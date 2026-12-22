using System.Globalization;
using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private bool captureSharpeningMaskToggleActive;
    private bool captureSharpeningMaskHoldActive;

    private bool EffectiveCaptureSharpeningMaskActive =>
        captureSharpeningMaskToggleActive || captureSharpeningMaskHoldActive;

    private void WireCaptureSharpeningPanel()
    {
        toolPaletteBuilder.SetCaptureSharpeningCard(CaptureSharpeningCard);
        CaptureSharpeningCard.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting ||
                canvasController.Transform.Active || inspectorController.PendingAllReset != null ||
                documentController.File == null)
                return;
            var (isRaw, isX3f, isCameraRawHdr, supportsRawDetail) = CaptureSharpeningSourceFlags();
            if (!EditorAdjustmentRules.CanEditCaptureSharpening(isRaw, isX3f, documentController.Settings, locked: false, supportsRawDetail, isCameraRawHdr))
            {
                RefreshControls();
                return;
            }
            documentController.Settings.CaptureSharpening = value;
            documentController.Interacting = dragging;
            if (!value.Enabled)
                ClearCaptureSharpeningMaskPreview(refresh: false);
            MarkEdited();
            RefreshControls();
            Schedule();
            if (EffectiveCaptureSharpeningMaskActive)
                RefreshCaptureSharpeningMaskPreview();
        };
        CaptureSharpeningCard.ResetRequested += ResetCaptureSharpening;
        CaptureSharpeningCard.SwitchToV4Requested += SwitchToV4FromCaptureSharpening;
        CaptureSharpeningCard.Zoom100Requested += () => ActualClicked(this, new RoutedEventArgs());
        CaptureSharpeningCard.MaskPreviewToggled += () =>
        {
            if (!documentController.Ready || documentController.Exporting || canvasController.Transform.Active) return;
            captureSharpeningMaskToggleActive = !captureSharpeningMaskToggleActive;
            SyncCaptureSharpeningMaskPreviewState();
        };
        CaptureSharpeningCard.MaskPreviewHoldChanged += active =>
        {
            if (!documentController.Ready || documentController.Exporting || canvasController.Transform.Active) return;
            captureSharpeningMaskHoldActive = active;
            SyncCaptureSharpeningMaskPreviewState();
        };
        viewport.Changed += () =>
        {
            if (documentController.Ready && !documentController.Closing && CaptureSharpeningCard.Visibility == Visibility.Visible)
                RefreshCaptureSharpeningControls();
        };
    }

    private (bool IsRaw, bool IsX3f, bool IsCameraRawHdr, bool SupportsRawDetail) CaptureSharpeningSourceFlags()
    {
        var file = documentController.File;
        var settings = documentController.Settings;
        var isRaw = file != null && PhotoInput.IsRaw(file);
        var isX3f = PhotoInput.IsX3f(file);
        var isCameraRawHdr = previewController.HdrSource is { IsCameraRaw: true, IsProRAW: false };
        var supportsRawDetail = settings.IsHDREditing
            ? (previewController.HdrSource is { IsCameraRaw: true, IsProRAW: false, SupportsRawDetail: true })
            : (previewController.Result?.SupportsRawDetail ?? false);
        return (isRaw, isX3f, isCameraRawHdr, supportsRawDetail);
    }

    private bool CanTransferCaptureSharpening()
    {
        var settings = documentController.Settings;
        if (settings.IsHDREditing) return false;
        var (isRaw, isX3f, _, supportsRawDetail) = CaptureSharpeningSourceFlags();
        return EditorAdjustmentRules.ShowsRawDetailToggle(isRaw, isX3f, settings, supportsRawDetail, isCameraRawHDR: false);
    }

    private CaptureSharpeningMaskKey BuildCaptureSharpeningMaskKey(Adjustments? settings = null) =>
        PreviewRenderCoordinator.CreateCaptureSharpeningMaskKey(
            documentController.OpenRevision,
            settings ?? documentController.Settings);

    private void SyncCaptureSharpeningMaskTarget() =>
        previewController.SetCaptureSharpeningMaskTarget(
            documentController.File != null ? BuildCaptureSharpeningMaskKey() : null);

    private bool ShouldShowCaptureSharpeningZoomHint()
    {
        if (viewport.ActualPixels)
            return viewport.Zoom < 0.995;
        if (viewport.SourceSize.Width > 0 && ResultCanvas.ImageBounds.Width > 0)
            return ResultCanvas.ImageBounds.Width < viewport.SourceSize.Width * 0.995;
        return true;
    }

    private void RefreshCaptureSharpeningControls()
    {
        var file = documentController.File;
        var settings = documentController.Settings;
        var (isRaw, isX3f, isCameraRawHdr, supportsRawDetail) = CaptureSharpeningSourceFlags();
        var showCard = EditorAdjustmentRules.ShowsCaptureSharpeningCard(isRaw, isX3f, settings, supportsRawDetail, isCameraRawHdr);
        var showRawDetailSummary = EditorAdjustmentRules.ShowsRawDetailToggle(isRaw, isX3f, settings, supportsRawDetail, isCameraRawHdr);
        var locked = documentController.Exporting || canvasController.Transform.Active ||
            inspectorController.PendingAllReset != null || IsAgentTakeoverLocked;
        var isV4 = settings.Processing == ProcessingIdentity.V4;
        var canEdit = EditorAdjustmentRules.CanEditCaptureSharpening(isRaw, isX3f, settings, locked, supportsRawDetail, isCameraRawHdr);

        toolPaletteBuilder.SetCaptureSharpeningCardEligible(showCard);

        var detailExpanded = inspectorController.IsGroupExpanded(EditorAdjustmentGroup.Detail) &&
            !inspectorController.IsLocalCategoryActive && !inspectorController.QuickPresetsVisible;
        if (!showCard || !detailExpanded || !canEdit || !settings.CaptureSharpening.Enabled)
            ClearCaptureSharpeningMaskPreview(refresh: true);

        SyncCaptureSharpeningMaskTarget();
        CaptureSharpeningCard.Refresh(
            settings.CaptureSharpening,
            previewController.Result?.CaptureSharpeningReport,
            isV4: isV4,
            aiDenoiseActive: settings.ActiveAIDenoise,
            canEdit: canEdit,
            showZoomHint: ShouldShowCaptureSharpeningZoomHint(),
            maskPreviewActive: EffectiveCaptureSharpeningMaskActive,
            sourceIdentity: (file, documentController.OpenRevision),
            canSwitchToV4: !locked,
            baseline: documentController.OpenBaselineCaptureSharpening);

        RawDetailPanel.Visibility = showRawDetailSummary ? Visibility.Visible : Visibility.Collapsed;
        RawDetailSummaryText.Text = FormatProcessingPopoverCaptureSharpeningSummary(
            settings.CaptureSharpening,
            settings.ActiveAIDenoise,
            previewController.Result?.CaptureSharpeningReport);
        RawDetailCaption.Text = settings.ActiveAIDenoise
            ? Loc.Text("AI 降噪开启时不生效。")
            : Loc.Text("在“细节”分组顶部可调节半径、噪点保护与蒙版预览。");
        JumpToCaptureSharpeningButton.IsEnabled = file != null && !locked;
    }

    private void RefreshCaptureSharpeningReportDisplay()
    {
        if (!documentController.Ready || documentController.Closing) return;
        var report = previewController.Result?.CaptureSharpeningReport;
        CaptureSharpeningCard.RefreshReport(report);
        if (RawDetailPanel.Visibility == Visibility.Visible)
        {
            RawDetailSummaryText.Text = FormatProcessingPopoverCaptureSharpeningSummary(
                documentController.Settings.CaptureSharpening,
                documentController.Settings.ActiveAIDenoise,
                report);
        }
    }

    internal static string FormatProcessingPopoverCaptureSharpeningSummary(
        CaptureSharpeningSettings settings,
        bool aiDenoiseActive,
        CaptureSharpeningReport? report)
    {
        if (aiDenoiseActive)
            return Loc.Text("捕获锐化：AI 降噪开启时跳过");
        if (!settings.Enabled)
            return Loc.Text("捕获锐化：关");
        var culture = CultureInfo.GetCultureInfo(Loc.Language);
        if (settings.RadiusMode == CaptureSharpeningRadiusMode.Auto)
        {
            if (report is { EstimatedAutoSigma: > 0f } r)
                return Loc.Format("捕获锐化：自动（{0} px）", r.EstimatedAutoSigma.ToString("0.00", culture));
            return Loc.Text("捕获锐化：自动");
        }
        return Loc.Format("捕获锐化：{0} px", settings.Radius.ToString("0.00", culture));
    }

    private void ResetCaptureSharpening()
    {
        if (!documentController.Ready || documentController.Exporting || canvasController.Transform.Active ||
            inspectorController.PendingAllReset != null || documentController.File == null)
            return;
        var (isRaw, isX3f, isCameraRawHdr, supportsRawDetail) = CaptureSharpeningSourceFlags();
        if (!EditorAdjustmentRules.CanEditCaptureSharpening(isRaw, isX3f, documentController.Settings, locked: false, supportsRawDetail, isCameraRawHdr))
            return;
        var resetTarget = documentController.OpenBaselineCaptureSharpening;
        if (documentController.Settings.CaptureSharpening == resetTarget) return;
        documentController.Settings.CaptureSharpening = resetTarget;
        MarkEdited();
        RefreshControls();
        Schedule();
    }

    private void SwitchToV4FromCaptureSharpening()
    {
        if (!documentController.Ready || documentController.Exporting || canvasController.Transform.Active ||
            inspectorController.PendingAllReset != null || documentController.File == null)
            return;
        if (documentController.Settings.Processing == ProcessingIdentity.V4) return;
        var initialCs = documentController.CaptureSharpeningDefaults.ToNewRawSettings();
        documentController.Settings.Processing = ProcessingIdentity.V4;
        documentController.OpenBaselineCaptureSharpening = initialCs;
        documentController.Settings.CaptureSharpening = initialCs;
        MarkEdited();
        RefreshControls();
        Schedule();
    }

    private void JumpToCaptureSharpeningClicked(object sender, RoutedEventArgs e)
    {
        ProcessingPopup.IsOpen = false;
        if (documentController.File == null || documentController.Exporting || canvasController.Transform.Active)
            return;
        workspaceController.WorkspaceLayout.SetMode(WorkspaceMode.Editing);
        workspaceController.WorkspaceLayout.ShowInspector();
        RefreshWorkspace();
        SelectGroup(EditorAdjustmentGroup.Detail);
    }

    private void SyncCaptureSharpeningMaskPreviewState()
    {
        var active = EffectiveCaptureSharpeningMaskActive;
        if (active) ClearSharpenMaskPreview(refresh: false);
        if (previewController.CaptureSharpeningMaskPreviewActive == active)
        {
            RefreshCaptureSharpeningControls();
            return;
        }
        previewController.CaptureSharpeningMaskPreviewActive = active;
        if (!active)
        {
            previewController.AdvanceCaptureSharpeningMaskEpoch();
            previewController.CaptureSharpeningMaskOverlay = null;
            RefreshCaptureSharpeningControls();
            RefreshViewingFrames();
            return;
        }
        RefreshCaptureSharpeningControls();
        RefreshCaptureSharpeningMaskPreview();
    }

    private void ClearCaptureSharpeningMaskPreview(bool refresh = false, bool evictWorker = false)
    {
        var hadFlag = captureSharpeningMaskToggleActive || captureSharpeningMaskHoldActive;
        captureSharpeningMaskToggleActive = false;
        captureSharpeningMaskHoldActive = false;
        var wasActive = previewController.ClearCaptureSharpeningMaskPreviewState(evictWorker) || hadFlag;
        if (refresh && wasActive && !documentController.Closing)
            RefreshViewingFrames();
    }

    private async void RefreshCaptureSharpeningMaskPreview()
    {
        if (documentController.Closing ||
            !previewController.CaptureSharpeningMaskPreviewActive ||
            documentController.File is not { } path ||
            previewController.Result?.Image == null)
            return;

        var settingsSnapshot = documentController.Settings.Clone();
        var maskKey = BuildCaptureSharpeningMaskKey(settingsSnapshot);
        var lut = documentController.Lut;
        var edge = Math.Clamp(previewController.PreviewLongEdge <= 0 ? 1600 : previewController.PreviewLongEdge, 256, 2000);
        previewController.SetCaptureSharpeningMaskTarget(maskKey);

        if (previewController.CaptureSharpeningMaskOverlay is { } existing && existing.Key == maskKey)
        {
            RefreshViewingFrames();
            return;
        }

        var epoch = previewController.AdvanceCaptureSharpeningMaskEpoch();
        ++previewController.CaptureSharpeningMaskInFlight;
        var gpuMode = RequestedGpuMode;
        try
        {
            var mask = await previewController.ScheduleCaptureSharpeningMaskRenderAsync(
                epoch,
                documentController.Paths,
                ResolveAIModelDirectory(),
                workspaceController.AiDiagnostics,
                gpuMode,
                workspaceController.AiPreference.DeviceID,
                worker => worker.RenderCaptureSharpeningMaskPreview(path, settingsSnapshot, lut, 0.0, 0.0, 1.0, 1.0, edge));
            if (mask != null &&
                !documentController.Closing &&
                previewController.CaptureSharpeningMaskPreviewActive &&
                epoch == previewController.CaptureSharpeningMaskRequestEpoch &&
                maskKey == BuildCaptureSharpeningMaskKey())
            {
                previewController.CaptureSharpeningMaskOverlay = (maskKey, mask);
                RefreshViewingFrames();
            }
        }
        catch (OperationCanceledException) { }
        catch (Exception error)
        {
            if (!documentController.Closing &&
                previewController.CaptureSharpeningMaskPreviewActive &&
                epoch == previewController.CaptureSharpeningMaskRequestEpoch &&
                maskKey == BuildCaptureSharpeningMaskKey())
            {
                Report(error);
            }
        }
        finally
        {
            if (previewController.CaptureSharpeningMaskInFlight > 0)
                --previewController.CaptureSharpeningMaskInFlight;
        }
    }
}
