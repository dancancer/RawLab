using System.IO;
using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    internal AdjustmentPayload PreviewAdjustmentPayload(AdjustmentScope scope)
    {
        var file = documentController.File;
        var currentEditRecord = documentController.CurrentEditRecord;
        if (file == null || currentEditRecord == null ||
            !StringComparer.OrdinalIgnoreCase.Equals(currentEditRecord.Identity.Path, Path.GetFullPath(file)) ||
            documentController.EditDirty || canvasController.Transform.Active || documentController.EditGesture != null ||
            documentController.Exporting || documentController.Closing || workspaceController.AiJob.State.IsRunning)
            throw new AdjustmentTransferException(AdjustmentFailure.Draft);
        var committed = currentEditRecord.Edit ?? new SavedEdit(currentEditRecord.Identity,
            PhotoInput.PrepareDefaultSettings(file).Capture(), null);
        var snapshot = new SavedEdit(currentEditRecord.Identity, documentController.Settings.Capture(), CurrentLookIdentity());
        return AdjustmentTransfer.PreviewCapture(scope, snapshot, committed, CurrentTransferContext());
    }

    internal string? AdjustmentSummaryLookName(string kind, string id) =>
        inspectorController.AdjustmentSummaryLookName(kind, id);

    internal AdjustmentPayload CapturePresetAdjustments(AdjustmentScope scope) =>
        AdjustmentTransfer.Capture(scope, CaptureVerifiedAdjustmentSource(), CurrentTransferContext());

    private SavedEdit CaptureVerifiedAdjustmentSource()
    {
        var file = documentController.File;
        var currentEditRecord = documentController.CurrentEditRecord;
        if (file == null || documentController.EditDirty || canvasController.Transform.Active ||
            documentController.EditGesture != null || documentController.Exporting ||
            documentController.Closing || workspaceController.AiJob.State.IsRunning)
            throw new AdjustmentTransferException(AdjustmentFailure.Draft);
        if (currentEditRecord == null || !StringComparer.OrdinalIgnoreCase.Equals(file, currentEditRecord.Identity.Path))
            throw new PhotoChangedException();
        var source = CaptureCurrentEdit();
        if (!currentEditRecord.Identity.SameFile(source.Identity)) throw new PhotoChangedException();
        return source;
    }

    private async void ShowPresetsClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.Closing || documentController.Exporting || inspectorController.TransferPreparing) return;
        while (!documentController.Closing)
        {
            var library = new AdjustmentPresetLibraryDialog(
                this,
                inspectorController.PresetStore,
                documentController.File != null && !workspaceController.AiJob.State.IsRunning,
                AdjustmentSummaryLookName);
            library.ShowDialog();
            if (library.SaveRequested)
            {
                if (!PrepareQuickPresetCommand()) return;
                ShowPresetSaveEditor();
                RefreshQuickPresets(true);
            }
            else if (library.ApplyRequested is { } preset)
            {
                if (!PrepareQuickPresetCommand()) return;
                ShowQuickPresets();
                await ApplyPresetToCurrentPhoto(preset);
                return;
            }
            else if (library.ApplyMultipleRequested is { } multiple)
            {
                await ApplyPresetToPhotos(multiple);
                return;
            }
            else
            {
                RefreshQuickPresets(true);
                return;
            }
        }
    }

    private void ShowPresetSaveEditor()
    {
        AdjustmentPresetNameDialog? editor = null;
        editor = new(this, "保存预设", Loc.Text("新预设"), true, (name, scope) =>
        {
            var payload = CapturePresetAdjustments(scope);
            try { inspectorController.PresetStore.Create(name, payload); return null; }
            catch (AdjustmentPresetException duplicate) when (duplicate.Reason == PresetFailure.DuplicateName && duplicate.Existing != null)
            {
                var confirmation = new AdjustmentPresetConfirmationDialog(editor!, duplicate.Existing, true);
                confirmation.ShowDialog();
                if (confirmation.Choice == PresetConfirmationChoice.Confirm)
                {
                    inspectorController.PresetStore.Overwrite(duplicate.Existing, payload);
                    return null;
                }
                return confirmation.Choice == PresetConfirmationChoice.SaveAs
                    ? Loc.Text("请输入不同的预设名称。")
                    : Loc.Text("同名预设已存在，请使用其他名称。");
            }
        },
        documentController.Settings.IsHDREditing,
        PreviewAdjustmentPayload,
        AdjustmentSummaryLookName,
        CurrentTransferContext().SupportsHDRCameraDevelopment);
        editor.ShowDialog();
    }
}
