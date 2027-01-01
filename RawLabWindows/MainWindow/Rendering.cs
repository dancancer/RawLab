using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

public partial class MainWindow
{
    private PreviewRenderCoordinator.Host? previewHost;
    private PreviewRenderCoordinator.Host PreviewHost => previewHost ??= new(
        GetFile: () => documentController.File,
        GetLut: () => agentController is { IsAssistantPreviewActive: true } ? ResolveActiveAssistantPreviewLut() : documentController.Lut,
        GetSettings: () => ResolveActiveAssistantPreviewSettings() ?? documentController.Settings,
        GetOpenRevision: () => documentController.OpenRevision,
        GetEditRevision: () => documentController.EditRevision,
        IsReady: () => documentController.Ready,
        IsSyncing: () => documentController.Syncing,
        SetSyncing: value => documentController.Syncing = value,
        IsInteracting: () => documentController.Interacting,
        IsClosing: () => documentController.Closing,
        IsExporting: () => documentController.Exporting,
        IsTransformActive: () => canvasController.Transform.Active,
        GetTransformGeneration: () => canvasController.TransformGeneration,
        GetTransformTool: () => canvasController.Transform.Tool,
        IsPreviewResizeEnabled: () => previewResize.IsEnabled,
        StopPreviewResize: () => previewResize.Stop(),
        StartPreviewResize: () => previewResize.Start(),
        GetExactReady: () => documentController.ExactReady,
        SetExactReady: value => documentController.ExactReady = value,
        GetRenderFailed: () => documentController.RenderFailed,
        SetRenderFailed: value => documentController.RenderFailed = value,
        GetAutoExposing: () => documentController.AutoExposing,
        SetAutoExposing: value => documentController.AutoExposing = value,
        GetAppPaths: () => documentController.Paths,
        GetAiDiagnostics: () => workspaceController.AiDiagnostics,
        GetAiPreference: () => workspaceController.AiPreference,
        GetAiJob: () => workspaceController.AiJob,
        GetRequestedGpuMode: () => RequestedGpuMode,
        GetRequestedAIBackend: () => RequestedAIBackend,
        ResolveAIModelDirectory: ResolveAIModelDirectory,
        IsAIResultReady: () => AIResultReady,
        ReconcileAI: ReconcileAI,
        HandleAIFailure: HandleAIFailure,
        GetPreviewGeometry: () => PreviewGeometry,
        GetPreviewLens: () => PreviewLens,
        SetTransformPreviewReady: value => canvasController.TransformPreviewReady = value,
        SetGeometryCanvasSize: (w, h) => GeometryEditor.SetCanvasSize(w, h),
        RefreshCropDraft: RefreshCropDraft,
        GetHslAccepted: () => (canvasController.HslAcceptedWork, canvasController.HslAcceptedSettings, canvasController.HslAcceptedRevision),
        SetHslAccepted: (w, s, r) =>
        {
            canvasController.HslAcceptedWork = w;
            canvasController.HslAcceptedSettings = s;
            canvasController.HslAcceptedRevision = r;
        },
        SetSourceNativeSize: size => canvasController.SourceNativeSize = size,
        CacheCurrentPhotoPreview: CacheCurrentPhotoPreview,
        SetAcceptedPhotoPreviewResources: resources => workspaceController.AcceptedPhotoPreviewResources = resources,
        GetViewportSourceWidth: () => (int)viewport.SourceSize.Width,
        SetViewportSourceSize: (w, h) => viewport.SetSourceSize(w, h),
        GetCanvasPreviewLongEdge: () => ResultCanvas.PreviewLongEdge,
        GetIsReferenceCurrent: () => ReferenceCurrent,
        IsInspectionNeedsReference: () => canvasController.Inspection.NeedsReference || ScopesNeedsReference,
        RefreshViewingFrames: RefreshViewingFrames,
        RefreshRenderLabels: RefreshRenderLabels,
        RefreshControls: RefreshControls,
        UpdateBusy: UpdateBusy,
        Report: Report,
        SetStatus: SetStatus,
        RenderScheduled: () => developingStatusPending = true,
        DeliverRenderNotices: StatusAfterRender,
        AfterRenderFailure: inspectorController.AfterRenderFailure,
        ClearPendingAllReset: ClearPendingAllReset,
        QueuePendingReset: QueuePendingReset,
        CancelProcessingMigration: CancelProcessingMigration,
        TryFinishPendingProcessingMigration: TryFinishPendingProcessingMigration,
        RefreshOpenViewSourceAsync: RefreshOpenViewSourceAsync,
        RecordPhotoImport: path =>
        {
            if (documentController.OpenRevision != documentController.PhotoImportReportedRevision)
            {
                documentController.PhotoImportReportedRevision = documentController.OpenRevision;
                documentController.UsageAnalytics.Record(new PhotoImportedEvent());
                documentController.DiagnosticSession.RecordBreadcrumb(
                    "import",
                    "photoImported",
                    "Photo imported and preview delivered",
                    new() { ["extension"] = Path.GetExtension(path) });
            }
        },
        RecordExactPreviewBreadcrumb: rendered =>
        {
            var fellBack = rendered.HDR == null && previewController.RenderedGpuMode == 1 && rendered.Backend != 3;
            documentController.DiagnosticSession.RecordBreadcrumb(
                "preview",
                fellBack ? "gpuFallback" : "exactPreviewRendered",
                fellBack ? "Preview fell back to CPU" : "Exact preview rendered",
                ExactPreviewContext(rendered),
                level: fellBack ? "warn" : "info");
        },
        RecordPreviewError: failure => documentController.DiagnosticSession.RecordError(
            "preview", "renderPreview", failure, BuildPreviewErrorContext()),
        ClearAiNotReady: () =>
        {
            workspaceController.AiNotReadyIdentity = null;
            workspaceController.AiNotReadyAttempts = 0;
        },
        CancelCanvasProbeInputs: CancelCanvasProbeInputs,
        FinishClose: FinishClose,
        DispatchUi: action => Dispatcher.BeginInvoke(action),
        AcceptProbeResult: (work, sample, current) =>
        {
            if (canvasController.CurveTarget.Matches(work.Probe!.Token)) AcceptCurveTarget(work, sample, current);
            else AcceptHslTarget(work, sample, current);
        },
        AcceptWbProbeResult: AcceptWbProbe,
        MarkEdited: MarkEdited,
        PrepareAdjustmentCommand: PrepareAdjustmentCommand,
        GetBaselineCaptureSharpening: () => documentController.OpenBaselineCaptureSharpening);

    internal void OpenFile(string path, BitmapSource? placeholder = null)
    {
        if (documentController.Exporting || documentController.Closing || IsAgentTakeoverLocked) return;
        try
        {
            path = workspaceController.Collection.CanonicalPath(Path.GetFullPath(path));
        }
        catch (Exception ex)
        {
            Report(ex);
            return;
        }
        if (TryBeginCloudOnlyOpen(path, placeholder)) return;
        CloseQuickPresets();
        CancelParameterInputs();
        CompleteOpenFile(path, placeholder, preProbedHdr: null, preResolved: null, preResolvedError: null, alreadyPreparedForSwitch: false);
    }

    private void CompleteOpenFile(
        string path,
        BitmapSource? placeholder,
        HDRSourceInfo? preProbedHdr,
        PhotoIdentityResolution? preResolved,
        Exception? preResolvedError,
        bool alreadyPreparedForSwitch)
    {
        var sourceChanged = false;
        try
        {
            HDRSourceInfo? openedHDR = preProbedHdr;
            if (!alreadyPreparedForSwitch)
            {
                if (!LibraryEntry.IsImage(path)) throw new InvalidOperationException(Loc.Text("请选择支持的照片文件。"));
                if (PhotoInput.IsHDRContainer(path)) PhotoInput.ProbeHDR(path, out openedHDR);
                else if (PhotoInput.IsRaw(path)) PhotoInput.ProbeCameraRaw(path, out openedHDR);
                CancelViewingInput();
                if (!ResolveTransformDraft() || !SaveEditsOrConfirmSwitchPhoto()) return;
            }
            ClearTransferNoticesOnSourceChange();
            ClearExternalReloadOnSourceChange();
            ClearSingleExportSizeEstimateCache();
            ResetAITask();
            CancelProcessingMigration();
            CancelCanvasProbeInputs();
            RestoreEdits(path, preResolved, preResolvedError);
            previewController.HdrSource = openedHDR;
            CancelViewingInput();
            previewController.ResetForNewSource(placeholder);
            canvasController.ResetForNewSource();
            ClearScopesCache();
            AnalogBridge.TrimMemory();
            InvalidateMaskOverlayCache();
            ClearLookPreviews();
            ResetCameraInputProfileUiState();
            previewResize.Stop();
            var otherPhoto = !StringComparer.OrdinalIgnoreCase.Equals(documentController.File, path);
            documentController.File = path;
            ForgetAssistantProposal();
            if (otherPhoto) agentController?.CancelTakeoverConfirmation();
            agentIpcServer?.UpdatePhotoPath(path);
            ReloadEditSnapshots();
            sourceChanged = true;
            documentController.RenderFailed = false;
            documentController.Interacting = false;
            documentController.ExactReady = false;
            documentController.PhotoInfo = null;
            ++documentController.PhotoInfoRevision;
            documentController.Syncing = true;
            documentController.LastExportedPath = null;
            ExportRevealButton.Visibility = Visibility.Collapsed;
            workspaceController.Collection.BeginEditing(
                workspaceController.Collection.Photos.FirstOrDefault(photo => StringComparer.OrdinalIgnoreCase.Equals(photo.Path, path))?.ID ?? "");
            viewport.Fit();
            workspaceController.SuspendedTransform = null;
            workspaceController.WorkspaceLayout.PhotoOpened();
            RefreshWorkspace();
            WorkspacePhotoOpened();
            viewport.SetSourceSize(0, 0);
            RefreshViewingFrames();
            previewController.PreviewLongEdge = previewController.RequestedPreviewLongEdge =
                ResultCanvas.PreviewLongEdge > 0 ? ResultCanvas.PreviewLongEdge : 2000;
            documentController.Syncing = false;
            RefreshPhotoInfo();
            BackendLabel.Text = Loc.Text("相机预览 · 正在显影");
            BackendLabel.ToolTip = BackendLabel.Text;
            BaselineLabel.Text = "";
            Title = "RawLab · " + Path.GetFileName(path);
            Welcome.Visibility = Visibility.Collapsed;
            var nextOpenRevision = documentController.Persistence.AdvanceOpenRevision();
            previewController.EmbeddedScheduler.Submit(new(path, nextOpenRevision));
            PumpEmbedded();
            TrackOpenViewSource(path, nextOpenRevision, documentController.CurrentEditRecord?.Identity ?? ViewSourceState.TryReadIdentity(path));
            EnsureLookWatch(documentController.Lut);
            _ = LoadPhotoInfo(path, documentController.PhotoInfoRevision);
            RefreshControls();
            RefreshCameraInputProfileStatusAsync();
            previewController.ResolvePrefetchState ??= ResolvePrefetchStateForPath;
            previewController.NotifyPhotoOpened(path, workspaceController.FolderPhotoOrder);
            Schedule(initialPreview: true);
            BeginProcessingMigration(path);
            QueueThumbnailRefresh();
        }
        catch (Exception ex)
        {
            ClearReferenceView(evictCache: true);
            if (sourceChanged)
            {
                documentController.Syncing = false;
                documentController.ExactReady = false;
                documentController.RenderFailed = true;
                RefreshRenderLabels();
                UpdateBusy();
            }
            Report(ex);
        }
    }

    private async Task LoadPhotoInfo(string path, long revision)
    {
        try
        {
            var info = await Task.Run(() => PhotoInfoReader.Read(path));
            if (documentController.Closing || revision != documentController.PhotoInfoRevision ||
                !StringComparer.OrdinalIgnoreCase.Equals(path, documentController.File)) return;
            documentController.PhotoInfo = info;
            RefreshPhotoInfo();
        }
        catch (Exception ex) when (PreviewFallback.ShouldDegrade(ex))
        {
            Trace.WriteLine($"Photo info read skipped for {path}: {ex.Message}");
        }
    }

    private void RefreshPhotoInfo()
    {
        if (documentController.PhotoInfo == null || documentController.PhotoInfoMode == PhotoInfoMode.Hidden)
        {
            InfoOverlay.Visibility = Visibility.Collapsed;
            InfoFileText.Text = InfoCaptureText.Text = "";
            return;
        }
        var text = documentController.PhotoInfoMode == PhotoInfoMode.File
            ? documentController.PhotoInfo.FileLine
            : documentController.PhotoInfo.CaptureLine;
        if (string.IsNullOrWhiteSpace(text))
        {
            InfoOverlay.Visibility = Visibility.Collapsed;
            InfoFileText.Text = InfoCaptureText.Text = "";
            return;
        }
        InfoFileText.Text = documentController.PhotoInfoMode == PhotoInfoMode.File ? text : "";
        InfoCaptureText.Text = documentController.PhotoInfoMode == PhotoInfoMode.Capture ? text : "";
        InfoOverlay.Visibility = Visibility.Visible;
    }

    private void InfoClicked(object sender, RoutedEventArgs e)
    {
        documentController.PhotoInfoMode = documentController.PhotoInfoMode.Next();
        RefreshPhotoInfo();
        RefreshControls();
    }

    internal Func<string, EmbeddedPreview> ReadEmbeddedPreviewHook
    {
        get => previewController.ReadEmbeddedPreviewHook;
        set => previewController.ReadEmbeddedPreviewHook = value;
    }

    internal Func<string, Adjustments, string?, int, bool, bool, Action?, PreviewFrame>? RenderPreviewHook
    {
        get => previewController.RenderPreviewHook;
        set => previewController.RenderPreviewHook = value;
    }

    private void PumpEmbedded() => previewController.PumpEmbedded(PreviewHost);
    private void UpdatePreviewSize(int edge) => previewController.UpdatePreviewSize(edge, PreviewHost, CancelCanvasProbeInputs);
    private void CommitPreviewSize() => previewController.CommitPreviewSize(PreviewHost);
    private void ResumePreview() => previewController.ResumePreview(PreviewHost);
    private int RenderEdge(bool proxy) => previewController.RenderEdge(proxy);
    private void Schedule(bool initialPreview = false, bool viewportOnly = false) => previewController.Schedule(PreviewHost, initialPreview, viewportOnly);
    private void Pump() => previewController.Pump(PreviewHost);

    private void ExposureModeChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
        documentController.Settings.ExposureMode = ExposureModeOrder.ModeForDisplayIndex(ExposureMode.SelectedIndex);
        MarkEdited();
        Schedule();
    }

    private void X3fRenderingChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting ||
            canvasController.Transform.Active || !PhotoInput.IsX3f(documentController.File) || X3fRendering.SelectedIndex is < 0 or > 1) return;
        var mode = (X3fMode)X3fRendering.SelectedIndex;
        if (mode == X3fMode.Normal) ResetAITask();
        documentController.Settings.SelectX3fMode(mode);
        MarkEdited();
        RefreshControls();
        Schedule();
    }

    private void ProcessingVersionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting ||
            canvasController.Transform.Active || inspectorController.PendingAllReset != null ||
            documentController.File == null || ProcessingVersion.SelectedIndex is < 0 or >= ProcessingIdentity.MaxSupportedVersion) return;
        var isRawSource = PhotoInput.IsRaw(documentController.File);
        var isX3fSource = PhotoInput.IsX3f(documentController.File);
        var isCameraRawHdr = previewController.HdrSource is { IsCameraRaw: true, IsProRAW: false };
        if (!EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource, isX3fSource, documentController.Settings, isCameraRawHdr)) return;
        var next = ProcessingVersion.SelectedIndex switch
        {
            0 => ProcessingIdentity.Legacy,
            1 => ProcessingIdentity.C5,
            2 => ProcessingIdentity.V3,
            3 => ProcessingIdentity.V4,
            _ => ProcessingIdentity.V5
        };
        if (documentController.Settings.Processing == next) return;
        documentController.Settings.Processing = next;
        MarkEdited();
        RefreshControls();
        Schedule();
        RefreshRenderIndicator(atOnce: true);
    }

    private (Adjustments Settings, string? Lut)? ResolvePrefetchStateForPath(string path, OriginalIdentity identity)
    {
        try
        {
            var record = documentController.EditStore?.ReadState(identity);
            if (record?.Edit is { } saved)
            {
                if (PhotoInput.IsX3f(path) && saved.Settings.X3fMode == X3fMode.Normal)
                    return null;
                return (saved.Settings.Restore(), documentController.ResolveLook(saved, inspectorController.LookLibrary));
            }
            return (PhotoInput.PrepareDefaultSettings(path, documentController.CaptureSharpeningDefaults), null);
        }
        catch
        {
            return null;
        }
    }

    private void GpuModeChanged(object sender, SelectionChangedEventArgs e)
    {
        if (documentController.Ready && !documentController.Syncing && !documentController.Exporting)
        {
            previewController.InvalidateWarmSessionsAndPrefetch();
            RefreshAIControls();
            Schedule();
        }
    }

    private void ResetGroupClicked(object sender, RoutedEventArgs e) =>
        RequestReset(new(EditorResetKind.Group, EditorAdjustmentRules.GroupFor(inspectorController.CurrentTool)));

    private void ResetAllClicked(object sender, RoutedEventArgs e) =>
        RequestReset(new(EditorResetKind.All));

    internal static Dictionary<string, string> ExactPreviewContext(RenderedImage rendered)
    {
        var context = new Dictionary<string, string>(StringComparer.Ordinal)
        {
            ["width"] = rendered.PixelWidth.ToString(),
            ["height"] = rendered.PixelHeight.ToString(),
            ["backend"] = rendered.Backend.ToString(),
        };
        if (!string.IsNullOrEmpty(rendered.X3fNotice)) context["x3fNotice"] = rendered.X3fNotice;
        return context;
    }

    private Dictionary<string, string> BuildPreviewErrorContext()
    {
        var s = documentController.Settings;
        var context = new Dictionary<string, string>(StringComparer.Ordinal)
        {
            ["x3fMode"] = s.X3fMode.ToString(),
            ["gpuMode"] = RequestedGpuMode.ToString(),
            ["processingVer"] = s.Processing.Version.ToString(),
            ["expMode"] = s.ExposureMode.ToString(),
            ["aiDenoise"] = s.AIDenoiseEnabled ? s.AIDenoiseMode : "off",
            ["hdrMode"] = s.IsHDREditing ? "hdr" : "sdr",
            ["csEnabled"] = s.CaptureSharpening.Enabled ? "true" : "false",
            ["hasLut"] = string.IsNullOrEmpty(documentController.Lut) ? "false" : "true",
            ["hasDcp"] = s.InputProfile != null ? "true" : "false",
            ["hasRecipe"] = s.MasterRecipeID != null ? "true" : "false",
        };
        if (documentController.File is { Length: > 0 } currentPath)
        {
            var ext = Path.GetExtension(currentPath);
            if (!string.IsNullOrEmpty(ext)) context["extension"] = ext;
            Native.AttachFileDiagnostics(context, currentPath);
        }
        return context;
    }

    private int RequestedGpuMode => WorkspaceLibraryController.RequestedGpuModeForGpuIndex(GpuMode.SelectedIndex);

    private bool CanAutoExpose =>
        !documentController.Closing && documentController.File != null && previewController.Result != null &&
        !AIBlocksOutput && !documentController.AutoExposing && !documentController.Exporting &&
        !IsAgentTakeoverLocked &&
        !previewController.Scheduler.Busy && !canvasController.Transform.Active &&
        (!documentController.Settings.IsHDREditing || RequestedGpuMode != 2);

    private async void AutoExposureClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.File == null || !CanAutoExpose) return;
        var path = documentController.File;
        var snapshot = documentController.Settings.Clone();
        var revision = documentController.EditRevision;
        var photoRevision = documentController.OpenRevision;
        var gpuMode = snapshot.IsHDREditing ? RequestedGpuMode : 1;
        var aiBackend = RequestedAIBackend;
        var aiDevice = workspaceController.AiPreference.DeviceID;
        documentController.AutoExposing = true;
        RefreshControls();
        try
        {
            var ev = await Task.Run(() =>
            {
                using var meter = CreateRenderEngine(gpuMode: gpuMode, aiBackend: aiBackend, aiDeviceID: aiDevice);
                return meter.AutoExposure(path, snapshot);
            });
            if (documentController.Closing || documentController.File != path || documentController.OpenRevision != photoRevision ||
                documentController.EditRevision != revision || !snapshot.Capture().SameAs(documentController.Settings.Capture()) ||
                (snapshot.IsHDREditing && RequestedGpuMode != gpuMode)) return;
            var exposure = documentController.Settings.IsHDREditing
                ? ev
                : NumericRange.For(ParameterSpec.All[(int)Parameter.Exposure]).Clamp(ev);
            if (documentController.Settings.IsHDREditing && documentController.Settings[Parameter.Exposure] == exposure) return;
            documentController.Settings.Set(Parameter.Exposure, exposure);
            MarkEdited();
            Schedule();
        }
        catch (Exception error)
        {
            if (!documentController.Closing && documentController.File == path &&
                documentController.OpenRevision == photoRevision && documentController.EditRevision == revision && !HandleAIFailure(error))
                Report(error);
        }
        finally
        {
            documentController.AutoExposing = false;
            if (!documentController.Closing) RefreshControls();
        }
    }

    private void AsShotClicked(object sender, RoutedEventArgs e)
    {
        if (canvasController.Transform.Active || documentController.Exporting) return;
        RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.WhiteBalance));
    }
}
