using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private bool HasUnsavedManualDraft => documentController.HasUnsavedManualDraft(
        canvasController.Transform.Active,
        editSaveTimer.IsEnabled,
        ParameterRows(AdjustmentPanel).Any(row => row.HasPendingInput));

    private (SavedEdit? CurrentUi, bool HasUnsavedManualDraft, (double Temperature, double Tint)? AsShot) CaptureExternalUiState() =>
        (documentController.CurrentEditRecord != null
            ? new SavedEdit(documentController.CurrentEditRecord.Identity, documentController.Settings.Capture(), CurrentLookIdentity())
            : null,
            HasUnsavedManualDraft,
            documentController.Settings.AsShot);

    private void StartExternalStoreWatcher() =>
        documentController.StartExternalStoreWatcher(
            inspectorController.PresetStore.RegistryPath,
            action => Dispatcher.BeginInvoke(action),
            HandleExternalPresetsFileChange,
            HandleExternalEditsFileChange);

    private void HandleExternalPresetsFileChange()
    {
        if (!inspectorController.PresetStore.HasExternalChangeSinceLastWrite())
            return;

        if (inspectorController.QuickPresetsVisible)
            RefreshQuickPresets(true);

        foreach (var dialog in OwnedWindows.OfType<AdjustmentPresetLibraryDialog>().Where(window => window.IsVisible))
            dialog.ReloadFromExternalChange();
    }

    private void FlushDeferredExternalEditsCheckIfNeeded()
    {
        if (documentController.Closing) return;
        var reloadResult = documentController.FlushDeferredExternalEditsCheckIfNeeded(CaptureExternalUiState, () => PhotoPreviewReady(""));
        ApplyExternalReloadResult(reloadResult);
    }

    private void HandleExternalEditsFileChange()
    {
        if (documentController.Closing) return;
        if (documentController.File != null &&
            documentController.EditStore?.HasExternalChangeSinceLastWrite(out _) == true)
        {
            ReloadEditSnapshots();
        }
        var reloadResult = documentController.HandleExternalEditsFileChange(CaptureExternalUiState, () => PhotoPreviewReady(""));
        ApplyExternalReloadResult(reloadResult);
    }

    internal void EvaluateExternalEditsRecord(PhotoEditState diskRecord, PathStatStamp? stamp = null)
    {
        var reloadResult = documentController.EvaluateExternalEditsRecord(diskRecord, stamp, CaptureExternalUiState());
        ApplyExternalReloadResult(reloadResult);
    }

    internal void ReloadExternalUpdate()
    {
        var reloadResult = documentController.ReloadExternalUpdate();
        ApplyExternalReloadResult(reloadResult, fromManualAccept: true);
    }

    internal void KeepManualDraftOnExternalUpdate()
    {
        documentController.KeepManualDraftOnExternalUpdate();
        RefreshExternalReloadBanner();
    }

    private void ClearExternalReloadOnSourceChange()
    {
        documentController.ClearExternalReloadOnSourceChange();
        RefreshExternalReloadBanner();
    }

    private void RefreshExternalReloadBanner()
    {
        ExternalReloadBanner.Visibility = documentController.Persistence.ExternalReloadBanner.Visible
            ? Visibility.Visible
            : Visibility.Collapsed;
        RefreshHDRPresentation();
    }

    private void ReloadExternalUpdateClicked(object sender, RoutedEventArgs e) => ReloadExternalUpdate();

    private void KeepManualDraftClicked(object sender, RoutedEventArgs e) => KeepManualDraftOnExternalUpdate();

    private void ApplyExternalReloadResult(ExternalReloadResult reloadResult, bool fromManualAccept = false)
    {
        RefreshExternalReloadBanner();
        if (reloadResult.Action != ExternalReloadAction.AutoReload || reloadResult.AdoptedRecord == null)
            return;

        if (fromManualAccept || reloadResult.FromManualAccept)
        {
            if (canvasController.Transform.Active)
            {
                canvasController.Transform.Cancel();
                EndTransform();
            }
            CancelParameterInputs();
            editSaveTimer.Stop();
            documentController.EditGesture = null;
            documentController.Interacting = false;
        }

        CancelCanvasProbeInputs();
        CancelProcessingMigration();
        ApplyAdoptedEditToUi(reloadResult.AdoptedRecord, reloadResult.PreviousRecord);
        ReloadEditSnapshots();
        documentController.ProcessingMigrationReceipt = documentController.File != null
            ? documentController.EditStore?.ReadProcessingMigration(documentController.File)
            : null;
        RefreshProcessingMigrationControls();
        RefreshCameraInputProfileStatusAsync();
    }
}
