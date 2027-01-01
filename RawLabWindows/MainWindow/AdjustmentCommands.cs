using System.IO;
using System.Windows;
using Microsoft.Win32;

namespace RawLab.Windows;

public partial class MainWindow
{
    private InspectorToolController.TransferHost? transferHost;
    private InspectorToolController.TransferHost TransferHost => transferHost ??= new(
        GetFile: () => documentController.File,
        GetLut: () => documentController.Lut,
        GetSettings: () => documentController.Settings,
        GetOpenRevision: () => documentController.OpenRevision,
        GetEditRevision: () => documentController.EditRevision,
        GetCurrentEditRecord: () => documentController.CurrentEditRecord,
        GetEditStore: () => documentController.EditStore,
        GetTransferSession: () => TransferSession,
        GetAppPaths: () => documentController.Paths,
        GetHdrSource: () => previewController.HdrSource,
        IsClosing: () => documentController.Closing,
        IsExporting: () => documentController.Exporting,
        IsEditDirty: () => documentController.EditDirty,
        IsTransformActive: () => canvasController.Transform.Active,
        HasEditGesture: () => documentController.EditGesture != null,
        IsAiRunning: () => workspaceController.AiJob.State.IsRunning,
        IsLookAvailable: () => LookAvailable,
        CreateRenderEngine: gpuMode => CreateRenderEngine(gpuMode),
        CaptureVerifiedAdjustmentSource: CaptureVerifiedAdjustmentSource,
        TryAdoptSavedEdit: saved => { AdoptSavedEdit(saved); return true; },
        HistoryTargetIsCurrent: HistoryTargetIsCurrent,
        ShowTransferNotices: ShowAdjustmentTransferNotices,
        BeginTransferPrepare: _ => BeginTransferPrepare(),
        ClearQuickPresetNotices: DisposeQuickPresetTransferNotices,
        RefreshQuickPresets: () => RefreshQuickPresets(),
        RefreshControls: RefreshControls,
        CancelQuickPreset: CancelQuickPreset);

    private IReadOnlySet<string> AvailableTransferLooks() => inspectorController.AvailableTransferLooks();

    private AdjustmentTransferContext CurrentTransferContext() =>
        inspectorController.CurrentTransferContext(
            documentController.File!,
            documentController.Settings,
            canvasController.Transform.Active || documentController.EditGesture != null,
            previewController.HdrSource) with
        {
            BaselineCaptureSharpening = documentController.OpenBaselineCaptureSharpening
        };

    private void CopyAdjustmentsClicked(object sender, RoutedEventArgs e)
    {
        if (!LookAvailable)
        {
            SetStatus(() => Loc.Text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。"), true);
            return;
        }
        if (!PrepareAdjustmentCommand()) return;
        try
        {
            var dialog = new AdjustmentScopeDialog(
                this,
                documentController.File!,
                scope =>
                {
                    try { CopyCurrentAdjustments(scope); return null; }
                    catch (Exception error) { return AdjustmentTransferPresentation.Error(error); }
                },
                hdr: documentController.Settings.IsHDREditing,
                preview: PreviewAdjustmentPayload,
                lookName: AdjustmentSummaryLookName,
                cameraRaw: CurrentTransferContext().SupportsHDRCameraDevelopment,
                supportsCaptureSharpening: CanTransferCaptureSharpening());
            if (dialog.ShowDialog() == true) SetStatus(() => Loc.Text("调整已复制。"), false);
        }
        catch (Exception error) { ShowAdjustmentError(error); }
    }

    internal AdjustmentPayload CopyCurrentAdjustments(AdjustmentScope scope) =>
        TransferSession.Copy(scope, CaptureVerifiedAdjustmentSource(), CurrentTransferContext());

    private async void PasteAdjustmentsClicked(object sender, RoutedEventArgs e)
    {
        if (!await PrepareAdjustmentCommandAsync()) return;
        if (TransferSession.Clipboard is not { } payload)
        {
            SetStatus(() => Loc.Text("尚未复制调整。请先从一张照片复制所需范围。"), true);
            return;
        }
        await ShowAdjustmentPreflight(payload, [documentController.File!]);
    }

    private async void PasteAdjustmentsToPhotosClicked(object sender, RoutedEventArgs e)
    {
        if (!await PrepareAdjustmentCommandAsync()) return;
        if (TransferSession.Clipboard is not { } payload)
        {
            SetStatus(() => Loc.Text("尚未复制调整。请先从一张照片复制所需范围。"), true);
            return;
        }
        var picker = new OpenFileDialog { Title = Loc.Text("选择目标照片"), Filter = Loc.Text("照片|") + LibraryEntry.ImageFilter, Multiselect = true };
        if (picker.ShowDialog(this) == true) await ShowAdjustmentPreflight(payload, picker.FileNames);
    }

    internal async Task<PreparedAdjustmentTransfer?> PrepareAdjustmentTargets(
        AdjustmentPayload payload,
        IEnumerable<string> paths,
        AdjustmentHistoryAction action = AdjustmentHistoryAction.Paste,
        OriginalIdentity? frozenSource = null,
        IReadOnlyDictionary<string, CollectionPhoto>? collectionTargets = null)
    {
        var pathList = paths as IReadOnlyList<string> ?? paths.ToArray();
        var promptOwner = action == AdjustmentHistoryAction.Synchronize
            ? workspaceController.CollectionWindow ?? (Window)this
            : this;
        if (!await ResolveBatchContentChangedIfNeededAsync(pathList, promptOwner))
            return null;
        return await inspectorController.PrepareAdjustmentTargets(payload, pathList, TransferHost, action, frozenSource, collectionTargets);
    }

    private async Task ShowAdjustmentPreflight(
        AdjustmentPayload payload,
        IEnumerable<string> paths,
        AdjustmentHistoryAction action = AdjustmentHistoryAction.Paste,
        string? sourceName = null)
    {
        if (inspectorController.TransferPreparing) return;
        CancelAutoAdjust();
        try
        {
            BeginTransferPrepare();
            var operation = await PrepareAdjustmentTargets(payload, paths, action);
            if (operation == null) return;
            if (operation.Targets.Count == 0) { SetStatus(() => Loc.Text("此目录没有照片。"), true); return; }
            var initial = operation.Targets.Select(t => new AdjustmentOutcome(t.ID, t.Unchanged ? AdjustmentStatus.Unchanged : AdjustmentStatus.Blocked,
                Error: t.Error, RequiresHistoryDecision: t.Error != null)).ToArray();
            var adopted = new Dictionary<string, Exception?>(StringComparer.OrdinalIgnoreCase);
            var session = TransferSession;
            AdjustmentResultDialog? dialog = null;
            dialog = new AdjustmentResultDialog(
                this,
                action == AdjustmentHistoryAction.Preset ? "应用预设" : "粘贴调整",
                initial,
                true,
                skipping =>
                {
                    var adoptedOutcomes = AdoptAdjustmentOutcomes(session.Apply(operation, skipping), adopted);
                    ShowAdjustmentTransferNotices(operation, adoptedOutcomes, AdjustmentTransferNoticeOrigin.Dialog, CurrentAdoptedSuccessfully(adoptedOutcomes));
                    return adoptedOutcomes;
                },
                Loc.Format("来源：{0} · {1} 项调整", sourceName ?? Path.GetFileName(payload.Source.Identifier), new AdjustmentSummary(payload).Count),
                () => session.Transactions.FirstOrDefault(t => t.ID == operation.ID)?.Parts ?? [],
                undo => RunAdjustmentHistory(operation.ID, null, undo, dialog!),
                payload,
                AdjustmentSummaryLookName,
                resolveNotices: operation.EffectiveNotices,
                onInvalidateNotices: InvalidateDialogTransferNotices,
                onDisposeNotices: DisposeDialogTransferNotices);
            dialog.ShowDialog();
        }
        catch (Exception error) { ShowAdjustmentError(error); }
    }

    private bool CurrentAdoptedSuccessfully(IReadOnlyList<AdjustmentOutcome> outcomes) =>
        InspectorToolController.CurrentAdoptedSuccessfully(documentController.File, outcomes);

    private void ApplyTransferBannerAction(AdjustmentTransferBannerAction action)
    {
        if (action.StatusToApply is { } status) SetStatus(status);
        else if (action.ClearStatusToEmpty) SetStatus("");
    }

    private void BeginTransferPrepare() =>
        ApplyTransferBannerAction(inspectorController.BeginTransferPrepare(localizedStatus));

    private void InvalidateDialogTransferNotices() =>
        ApplyTransferBannerAction(inspectorController.InvalidateDialogTransferNotices(localizedStatus));

    private void DisposeDialogTransferNotices() =>
        ApplyTransferBannerAction(inspectorController.DisposeDialogTransferNotices(localizedStatus));

    private void DisposeQuickPresetTransferNotices() =>
        ApplyTransferBannerAction(inspectorController.DisposeQuickPresetTransferNotices(localizedStatus));

    private void ClearTransferNoticesOnSourceChange() =>
        ApplyTransferBannerAction(inspectorController.ClearTransferNoticesOnSourceChange());

    private void ClearTransferNoticesOnUserEdit() =>
        ApplyTransferBannerAction(inspectorController.ClearTransferNoticesOnUserEdit(localizedStatus));

    private void ShowAdjustmentTransferNotices(
        PreparedAdjustmentTransfer operation,
        IReadOnlyList<AdjustmentOutcome>? outcomes,
        AdjustmentTransferNoticeOrigin origin,
        bool appliedCurrentPhoto) =>
        ApplyTransferBannerAction(inspectorController.ShowAdjustmentTransferNotices(
            operation, outcomes, origin, appliedCurrentPhoto,
            documentController.OpenRevision, documentController.EditRevision, localizedStatus));

    private IReadOnlyList<AdjustmentOutcome> AdoptAdjustmentOutcomes(
        IReadOnlyList<AdjustmentOutcome> outcomes,
        Dictionary<string, Exception?> adopted) =>
        inspectorController.AdoptAdjustmentOutcomes(
            outcomes,
            adopted,
            documentController.File,
            AdoptSavedEdit,
            CancelQuickPreset);

    private void UndoAdjustmentClicked(object sender, RoutedEventArgs e) => RunPhotoHistory(true);
    private void RedoAdjustmentClicked(object sender, RoutedEventArgs e) => RunPhotoHistory(false);

    private void RunPhotoHistory(bool undo)
    {
        if (undo && HandleObjectSelectUndo()) return;
        // 和 Mac 一样，蒙版或污点没松手时不撤销，否则拖动会接着改撤销前的样子。
        if (ResultCanvas.LocalDragActive || !PrepareAdjustmentCommand() || TransferSession.PhotoHistoryID(documentController.File!, undo) is not { } id) return;
        RunAdjustmentHistory(id, documentController.File, undo, this);
    }

    private void ShowAdjustmentHistoryClicked(object sender, RoutedEventArgs e)
    {
        if (!PrepareAdjustmentCommand()) return;
        AdjustmentHistoryDialog? dialog = null;
        dialog = new(this, () => TransferSession.Transactions, (id, undo) => RunAdjustmentHistory(id, null, undo, dialog!));
        dialog.ShowDialog();
    }

    private void RunAdjustmentHistory(Guid id, string? photo, bool undo, Window owner)
    {
        ClearTransferNoticesOnUserEdit();
        var adopted = new Dictionary<string, Exception?>(StringComparer.OrdinalIgnoreCase);
        IReadOnlyList<AdjustmentOutcome> Run(IReadOnlySet<string> skipped)
        {
            var previousFile = documentController.File;
            var previousLayerIds = documentController.Settings.LocalMasks.Layers
                .Select(l => l.Id)
                .ToHashSet(StringComparer.Ordinal);
            var results = photo != null
                ? skipped.Contains(photo)
                    ? new[] { new AdjustmentOutcome(photo, AdjustmentStatus.Skipped) }
                    : undo ? TransferSession.UndoPhoto(photo, id, HistoryTargetIsCurrent) : TransferSession.RedoPhoto(photo, id, HistoryTargetIsCurrent)
                : undo ? TransferSession.UndoTransaction(id, skipped, HistoryTargetIsCurrent) : TransferSession.RedoTransaction(id, skipped, HistoryTargetIsCurrent);
            var outcomes = AdoptAdjustmentOutcomes(results, adopted);
            if (string.Equals(previousFile, documentController.File, StringComparison.OrdinalIgnoreCase))
                SelectRestoredMaskLayer(previousLayerIds);
            return outcomes;
        }
        var initial = Run(new HashSet<string>(StringComparer.OrdinalIgnoreCase));
        if (initial.Any(o => o.Error != null)) new AdjustmentResultDialog(owner, undo ? "撤销" : "重做", initial, false, Run).ShowDialog();
    }

    private void SelectRestoredMaskLayer(HashSet<string> previousLayerIds)
    {
        var masks = documentController.Settings.LocalMasks;
        for (var i = masks.Layers.Count - 1; i >= 0; i--)
        {
            if (previousLayerIds.Contains(masks.Layers[i].Id)) continue;
            // 仅由 Undo/Redo 选中恢复回来的图层（不改动 ApplyAdoptedEditToUi，外部热重载/Agent 保持原选中）。
            MaskEditor.SelectLayerFromHistory(i, masks);
            RefreshLocalTools();
            return;
        }
    }

    private void ShowAdjustmentError(Exception error) =>
        MessageBox.Show(this, AdjustmentTransferPresentation.Error(error), Loc.Text("调整未应用"), MessageBoxButton.OK, MessageBoxImage.Information);

    private void EditMenuOpened(object sender, RoutedEventArgs e)
    {
        var locked = IsAgentTakeoverLocked;
        PresetsAdjustmentMenu.IsEnabled = !documentController.Exporting && !documentController.Closing && !inspectorController.TransferPreparing && !locked;
        var enabled = documentController.File != null && !documentController.Exporting && !documentController.Closing &&
            !workspaceController.AiJob.State.IsRunning && !locked;
        SnapshotsAdjustmentMenu.IsEnabled = enabled && !canvasController.Transform.Active;
        UndoAdjustmentMenu.IsEnabled = enabled && (objectSelectState.CanStepBack || documentController.AdjustmentSession?.PhotoHistoryID(documentController.File!, true) != null);
        RedoAdjustmentMenu.IsEnabled = enabled && documentController.AdjustmentSession?.PhotoHistoryID(documentController.File!, false) != null;
        CopyAdjustmentMenu.IsEnabled = enabled && LookAvailable;
        HistoryAdjustmentMenu.IsEnabled = enabled;
        ExportTransferJsonMenu.IsEnabled = enabled && !canvasController.Transform.Active && LookAvailable;
        ImportTransferJsonMenu.IsEnabled = enabled && !canvasController.Transform.Active;
        PasteAdjustmentMenu.IsEnabled = PastePhotosAdjustmentMenu.IsEnabled = enabled && documentController.AdjustmentSession?.Clipboard != null;
    }

    private async void ExportTransferJsonClicked(object sender, RoutedEventArgs e)
    {
        if (!LookAvailable)
        {
            SetStatus(() => Loc.Text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。"), true);
            return;
        }
        if (!await PrepareAdjustmentCommandAsync()) return;
        try
        {
            var json = ExportAdjustmentTransferJson();
            var picker = new SaveFileDialog
            {
                Title = Loc.Text("导出调整参数 JSON…"),
                Filter = "JSON (*.json)|*.json",
                DefaultExt = ".json",
                FileName = Path.GetFileNameWithoutExtension(documentController.File!) + "-transfer.json"
            };
            if (picker.ShowDialog(this) != true) return;
            File.WriteAllText(picker.FileName, json);
            SetSaveNotice("调整已保存", "", false);
        }
        catch (Exception error) { ShowAdjustmentError(error); }
    }

    private async void ImportTransferJsonClicked(object sender, RoutedEventArgs e)
    {
        if (!await PrepareAdjustmentCommandAsync()) return;
        var picker = new OpenFileDialog
        {
            Title = Loc.Text("导入调整参数 JSON…"),
            Filter = "JSON (*.json)|*.json",
            Multiselect = false
        };
        if (picker.ShowDialog(this) != true) return;
        try
        {
            var json = File.ReadAllText(picker.FileName);
            await ImportAdjustmentTransferJsonAsync(json);
        }
        catch (Exception error) { ShowAdjustmentError(error); }
    }

    internal string ExportAdjustmentTransferJson()
    {
        var context = CurrentTransferContext();
        var fields = documentController.Settings.IsHDREditing
            ? AdjustmentFields.HDRTransferFields(context.SupportsHDRCameraDevelopment)
            : AdjustmentFields.All.ToHashSet();
        var payload = AdjustmentTransfer.Capture(
            AdjustmentScope.Custom(fields, includeCaptureSharpening: CanTransferCaptureSharpening()),
            CaptureVerifiedAdjustmentSource(),
            context);
        return payload.ToIndentedJson();
    }

    internal async Task ImportAdjustmentTransferJsonAsync(string json)
    {
        var payload = AdjustmentPayload.Parse(json);
        var operation = await PrepareAdjustmentTargets(payload, [documentController.File!], AdjustmentHistoryAction.Paste);
        if (operation == null) return;
        if (operation.Targets.FirstOrDefault()?.Error is { } targetError) throw targetError;
        var adopted = new Dictionary<string, Exception?>(StringComparer.OrdinalIgnoreCase);
        var outcomes = AdoptAdjustmentOutcomes(TransferSession.Apply(operation), adopted);
        ShowAdjustmentTransferNotices(operation, outcomes, AdjustmentTransferNoticeOrigin.Dialog, CurrentAdoptedSuccessfully(outcomes));
        if (outcomes.FirstOrDefault(o => o.Error != null) is { Error: { } failure }) throw failure;
        ClearExternalReloadOnSourceChange();
    }
}
