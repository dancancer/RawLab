using System.IO;
using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    internal bool CanCaptureCurrentLook =>
        LookAvailable &&
        (documentController.Settings.IsHDREditing
            ? documentController.Settings.HDR is not { Mode: HDRMode.Hdr } hdr ||
              hdr.LookSettings.AssetIsAvailable(documentController.Paths.HdrLooksDirectory)
            : !previewController.LookDegraded &&
              (documentController.Settings.MasterRecipeID == null ||
               documentController.Settings.Recipe?.IsLookAvailable(documentController.Settings.MasterRecipeSettingsVersion) == true));

    internal bool CanCapturePresetPhoto =>
        documentController.File != null &&
        !documentController.Closing &&
        !documentController.Exporting &&
        !workspaceController.AiJob.State.IsRunning &&
        !canvasController.Transform.Active &&
        CanCaptureCurrentLook;

    private string MissingLookTransferIdentifier()
    {
        if (documentController.Settings.HDR is { Mode: HDRMode.Hdr } hdr && !hdr.LookSettings.IsDefault)
            return !string.IsNullOrWhiteSpace(hdr.LookSettings.Name) ? hdr.LookSettings.Name : "HDR LUT";
        if (documentController.Settings.MasterRecipeID is { Length: > 0 } recipeId)
            return "recipe:" + recipeId;
        return CurrentLookIdentity() is { Length: > 0 } id ? id : documentController.Lut ?? "look";
    }

    internal AdjustmentPayload PreviewAdjustmentPayload(AdjustmentScope scope)
    {
        var file = documentController.File;
        if (file != null && !CanCaptureCurrentLook)
            throw new AdjustmentTransferException(AdjustmentFailure.MissingLook, MissingLookTransferIdentifier());
        var currentEditRecord = documentController.CurrentEditRecord;
        if (file == null || currentEditRecord == null ||
            !StringComparer.OrdinalIgnoreCase.Equals(currentEditRecord.Identity.Path, Path.GetFullPath(file)) ||
            documentController.EditDirty || canvasController.Transform.Active || documentController.EditGesture != null ||
            documentController.Exporting || documentController.Closing || workspaceController.AiJob.State.IsRunning)
            throw new AdjustmentTransferException(AdjustmentFailure.Draft);
        var committed = currentEditRecord.Edit ?? new SavedEdit(currentEditRecord.Identity,
            documentController.PrepareOpenBaselineDefaultSettings(file).Capture(), null);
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
        if (file != null && !CanCaptureCurrentLook)
            throw new AdjustmentTransferException(AdjustmentFailure.MissingLook, MissingLookTransferIdentifier());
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
            var canUsePhoto = documentController.File != null && !workspaceController.AiJob.State.IsRunning;
            var library = new AdjustmentPresetLibraryDialog(
                this,
                inspectorController.PresetStore,
                canUsePhoto,
                AdjustmentSummaryLookName,
                canSavePhoto: canUsePhoto && CanCaptureCurrentLook);
            library.ShowDialog();
            if (library.SaveRequested)
            {
                if (!CanCaptureCurrentLook)
                {
                    SetStatus(() => Loc.Text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。"), true);
                    return;
                }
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

    internal void ShowPresetSaveEditor()
    {
        if (!CanCaptureCurrentLook)
        {
            SetStatus(() => Loc.Text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。"), true);
            return;
        }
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
        CurrentTransferContext().SupportsHDRCameraDevelopment,
        CanTransferCaptureSharpening());
        editor.ShowDialog();
    }

    internal void ShowXmpPresetImport(XmpPresetImportDraft draft)
    {
        if (documentController.Closing || documentController.Exporting) return;
        var dialog = new XmpPresetImportDialog(
            this,
            draft,
            inspectorController.PresetStore,
            AdjustmentSummaryLookName);
        if (dialog.ShowDialog() == true)
            RefreshQuickPresets(true);
    }
}
