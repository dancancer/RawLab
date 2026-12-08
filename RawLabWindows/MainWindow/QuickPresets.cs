using Microsoft.Win32;

namespace RawLab.Windows;

public partial class MainWindow
{
    internal QuickPresetPhase QuickPresetPhase => inspectorController.QuickPreset.Phase;
    internal Func<Task>? QuickPresetPrepared
    {
        get => inspectorController.QuickPresetPrepared;
        set => inspectorController.QuickPresetPrepared = value;
    }

    private void PreserveQuickPresetInputs()
    {
        foreach (var row in ParameterRows(AdjustmentPanel).Where(row => row.IsVisible)) row.PreserveInputForUpdateNavigation();
    }

    internal void ShowQuickPresets()
    {
        if (documentController.File == null || documentController.Closing || documentController.Exporting) return;
        if (!ResolveTransformDraft()) return;
        PreserveQuickPresetInputs();
        CancelAllCanvasProbes();
        if (InspectorExpansionRules.AllowsToolCoExpansion(inspectorController.ExpansionMode))
            inspectorController.SuspendForModal();
        inspectorController.LocalGroupExpanded = false;
        if (inspectorController.ToolMode is EditorToolMode.LocalMasks or EditorToolMode.SpotHeal)
            inspectorController.ApplyToolSelection(EditorAdjustmentRules.NormalizeTool(inspectorController.CurrentTool, documentController.Settings.IsHDREditing));
        inspectorController.QuickPresetsVisible = true;
        inspectorController.ExpandedGroup = EditorAdjustmentGroup.Looks;
        workspaceController.SuspendedTransform = null;
        workspaceController.WorkspaceLayout.SetMode(WorkspaceMode.Editing);
        workspaceController.WorkspaceLayout.ShowInspector();
        RefreshWorkspace();
        RefreshQuickPresets(reload: true);
        RefreshControls();
    }

    internal void CloseQuickPresets() => CloseQuickPresets(restoreSuspended: true, refresh: true);

    private void CloseQuickPresets(bool restoreSuspended, bool refresh = true)
    {
        if (!inspectorController.QuickPresetsVisible) return;
        CancelQuickPreset();
        inspectorController.QuickPresetsVisible = false;
        if (InspectorExpansionRules.AllowsToolCoExpansion(inspectorController.ExpansionMode))
        {
            if (restoreSuspended)
                inspectorController.RestoreFromModalAndApply(documentController.Settings.IsHDREditing);
        }
        else
        {
            inspectorController.ExpandedGroup = EditorAdjustmentRules.GroupFor(inspectorController.CurrentTool);
        }
        if (refresh) RefreshControls();
    }

    internal void CancelQuickPreset()
    {
        inspectorController.ResetQuickPresetState();
        DisposeQuickPresetTransferNotices();
        RefreshQuickPresets();
        RefreshControls();
    }

    private bool PrepareQuickPresetCommand()
    {
        foreach (var row in ParameterRows(AdjustmentPanel).Where(row => row.HasPendingInput))
        {
            if (row.Commit()) continue;
            CloseQuickPresets();
            row.Number.Focus();
            return false;
        }
        return PrepareAdjustmentCommand();
    }

    private Task<bool> PrepareQuickPresetCommandAsync()
    {
        foreach (var row in ParameterRows(AdjustmentPanel).Where(row => row.HasPendingInput))
        {
            if (row.Commit()) continue;
            CloseQuickPresets();
            row.Number.Focus();
            return Task.FromResult(false);
        }
        return PrepareAdjustmentCommandAsync();
    }

    internal Task ApplyPresetToCurrentPhoto(AdjustmentPreset preset) =>
        inspectorController.ApplyPresetToCurrentPhoto(preset, TransferHost, PrepareQuickPresetCommandAsync, AdoptAdjustmentOutcomes);

    internal void UndoQuickPreset() =>
        inspectorController.UndoQuickPreset(TransferHost, PrepareQuickPresetCommand, AdoptAdjustmentOutcomes);

    private void RefreshQuickPresets(bool reload = false)
    {
        if (!inspectorController.QuickPresetsVisible) return;
        if (reload)
        {
            try
            {
                inspectorController.QuickPresetLibrary = inspectorController.PresetStore.List();
                inspectorController.QuickPresetLibraryError = null;
            }
            catch (Exception error)
            {
                inspectorController.QuickPresetLibrary = [];
                inspectorController.QuickPresetLibraryError = AdjustmentPresetPresentation.Error(error);
            }
        }
        QuickPresetSurface.Content = QuickPresetView.Build(
            inspectorController.QuickPresetLibrary,
            inspectorController.QuickPresetLibraryError,
            inspectorController.QuickPreset,
            AdjustmentSummaryLookName,
            () => ShowPresetsClicked(this, new()),
            () =>
            {
                if (!CanCaptureCurrentLook)
                {
                    SetStatus(() => Loc.Text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。"), true);
                    RefreshQuickPresets();
                    return;
                }
                if (PrepareQuickPresetCommand()) ShowPresetSaveEditor();
                RefreshQuickPresets(true);
            },
            () => RefreshQuickPresets(true),
            async preset => await ApplyPresetToCurrentPhoto(preset),
            async preset => await ApplyPresetToPhotos(preset),
            UndoQuickPreset,
            CancelQuickPreset,
            canSave: CanCapturePresetPhoto);
    }

    private void RefreshQuickPresetAvailability()
    {
        if (!inspectorController.QuickPresetsVisible) return;
        QuickPresetView.UpdateSaveEnabled(
            QuickPresetSurface.Content,
            CanCapturePresetPhoto,
            inspectorController.QuickPresetLibraryError,
            inspectorController.QuickPreset);
    }

    private async Task ApplyPresetToPhotos(AdjustmentPreset preset)
    {
        if (!await PrepareQuickPresetCommandAsync()) return;
        CancelQuickPreset();
        var picker = new OpenFileDialog { Title = Loc.Text("选择目标照片"), Filter = Loc.Text("照片|") + LibraryEntry.ImageFilter, Multiselect = true };
        if (picker.ShowDialog(this) == true)
            await ShowAdjustmentPreflight(preset.Payload, picker.FileNames, AdjustmentHistoryAction.Preset, preset.Name);
    }
}
