using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private AdjustmentTransferSession TransferSession => documentController.TransferSession;

    private void InitializeAdjustmentHistory()
    {
        AdjustmentPanel.AddHandler(ParameterRow.GestureStartedEvent, new RoutedEventHandler((_, _) => BeginEditGesture()));
        AdjustmentPanel.AddHandler(ParameterRow.GestureCancelledEvent, new RoutedEventHandler((_, _) => CancelEditGesture()));
        AdjustmentPanel.AddHandler(ParameterRow.GestureCompletedEvent, new RoutedEventHandler((_, _) =>
        {
            documentController.EditGesture = null;
            var wasInteracting = documentController.Interacting;
            if (!canvasController.Transform.Active) documentController.Interacting = false;
            if (wasInteracting && !documentController.Interacting) RefreshControls();
        }));
    }

    private void BeginEditGesture()
    {
        CancelAutoAdjust();
        documentController.BeginEditGesture(
            canvasController.Transform.Active,
            CancelEditGesture,
            () => CurrentOrReadViewSource(),
            inspectorController.LookLibrary,
            SetSaveNotice);
    }

    private void CancelEditGesture() =>
        documentController.CancelEditGesture(
            inspectorController.LookLibrary,
            () => editSaveTimer.Stop(),
            ClearTransferNoticesOnUserEdit,
            RefreshControls,
            () => previewController.CoversMaskChange(PreviewHost),
            () => Schedule(),
            EnqueueSaveEdits);

    private AdjustmentOutcome CommitCurrentEdit(AdjustmentSnapshot snapshot) =>
        documentController.CommitCurrentEdit(
            snapshot,
            () => CurrentOrReadViewSource(),
            inspectorController.LookLibrary,
            OnEditSaveApplied,
            OnEditSaveFailed,
            FlushDeferredExternalEditsCheckIfNeeded);

    private string? ResolveLook(SavedEdit saved) =>
        documentController.ResolveLook(saved, inspectorController.LookLibrary);

    private void AdoptSavedEdit(PhotoEditState saved)
    {
        var previous = documentController.Persistence.AdoptSavedEdit(
            saved,
            canvasController.Transform.Active || documentController.EditGesture != null);
        if (previous == null) return;
        ApplyAdoptedEditToUi(saved, previous);
    }

    private void ApplyAdoptedEditToUi(PhotoEditState saved, PhotoEditState? previous)
    {
        if (documentController.File == null) return;
        CancelAutoAdjust();
        var calibration = documentController.Settings.AsShot;
        var previousLook = previous?.Edit?.Look;
        var restored = saved.Edit?.Settings.Restore() ?? documentController.PrepareOpenBaselineDefaultSettings(documentController.File);
        if (calibration != null) restored.ResolveWhiteBalance(calibration);
        var restoredLook = saved.Edit is { } edit ? ResolveLook(edit) : null;
        var (replaced, replacedLook) = (documentController.Settings, documentController.Lut);
        documentController.Settings = restored;
        documentController.Lut = restoredLook;
        SyncMaskLayerIsolation(allowReschedule: false);
        InvalidateMaskOverlayCache();
        var covered = documentController.OnlyMasksChangedFrom(replaced, replacedLook) && previewController.CoversMaskChange(PreviewHost);
        if (!covered) ResetAITask();
        if (inspectorController.EnsureLookEntryForPath(documentController.Lut))
            BuildFilms();
        RecordRecentLook(previousLook, saved.Edit?.Look);
        RefreshControls();
        if (!covered) Schedule();
    }

    private bool PrepareAdjustmentCommand()
    {
        CancelCanvasProbeInputs();
        if (documentController.File == null || documentController.Exporting || documentController.Closing ||
            workspaceController.AiJob.State.IsRunning || IsAgentTakeoverLocked) return false;
        foreach (var row in ParameterRows(AdjustmentPanel).Where(row => row.IsVisible && row.IsEnabled))
        {
            if (row.Commit()) continue;
            row.Number.Focus();
            return false;
        }
        if (documentController.EditGesture != null) return false;
        return ResolveTransformDraft() && SaveEdits();
    }

    private async Task<bool> PrepareAdjustmentCommandAsync()
    {
        CancelCanvasProbeInputs();
        if (documentController.File == null || documentController.Exporting || documentController.Closing ||
            workspaceController.AiJob.State.IsRunning || IsAgentTakeoverLocked) return false;
        foreach (var row in ParameterRows(AdjustmentPanel).Where(row => row.IsVisible && row.IsEnabled))
        {
            if (row.Commit()) continue;
            row.Number.Focus();
            return false;
        }
        if (documentController.EditGesture != null) return false;
        return ResolveTransformDraft() && await FlushSaveEditsAsync();
    }

    private bool HistoryTargetIsCurrent(string path) =>
        !StringComparer.OrdinalIgnoreCase.Equals(path, documentController.File) ||
        (!documentController.EditDirty && !canvasController.Transform.Active && documentController.EditGesture == null &&
         !documentController.Exporting && !documentController.Closing && !workspaceController.AiJob.State.IsRunning);

    internal bool ReloadCurrentAdjustments()
    {
        if (documentController.File == null) return false;
        try
        {
            _ = documentController.EditStore!.ReadState(documentController.File);
            documentController.EditGesture = null;
            documentController.Persistence.DiscardDirtyState();
            documentController.Interacting = false;
            if (canvasController.Transform.Active)
            {
                canvasController.Transform.Cancel();
                EndTransform();
            }
            editNoticeTimer.Stop();
            SaveState.Text = "";
            documentController.SaveNoticeKey = null;
            RetrySave.Visibility = Visibility.Collapsed;
            var opened = documentController.OpenRevision;
            OpenFile(documentController.File);
            return documentController.OpenRevision != opened;
        }
        catch (Exception error)
        {
            ShowAdjustmentError(error);
            return false;
        }
    }
}
