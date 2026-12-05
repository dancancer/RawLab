using System.IO;
using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private EditorDocumentController.MigrationHost? migrationHost;
    private EditorDocumentController.MigrationHost MigrationHost => migrationHost ??= new(
        GetRequestedGpuMode: () => RequestedGpuMode,
        IsLookAvailable: () => LookAvailable,
        GetCurrentViewSource: () => CurrentViewSource,
        CreateRenderEngine: gpu => CreateRenderEngine(gpuMode: gpu),
        IsTransformActive: () => canvasController.Transform.Active,
        IsAiRunning: () => workspaceController.AiJob.State.IsRunning,
        HasPreviewResult: () => previewController.Result != null,
        DispatchUi: action => Dispatcher.BeginInvoke(action),
        RefreshProcessingMigrationControls: RefreshProcessingMigrationControls,
        RefreshControls: RefreshControls,
        Schedule: () => Schedule(),
        ResetAITask: ResetAITask,
        Report: Report,
        FlushDeferredExternalEditsCheckIfNeeded: FlushDeferredExternalEditsCheckIfNeeded);

    private void CancelProcessingMigration()
    {
        documentController.CancelProcessingMigration();
        RefreshProcessingMigrationControls();
    }

    private void BeginProcessingMigration(string path) =>
        documentController.BeginProcessingMigration(path, MigrationHost);

    private void TryFinishPendingProcessingMigration() =>
        documentController.TryFinishPendingProcessingMigration(MigrationHost);

    private void ClearProcessingMigrationReceiptState()
    {
        documentController.ClearProcessingMigrationReceiptState();
        RefreshProcessingMigrationControls();
    }

    private void RefreshProcessingMigrationControls()
    {
        if (ProcessingMigrationState == null || RollbackProcessingMigrationButton == null) return;
        var currentOld = documentController.Settings.Processing.Version is 1 or 2;
        var receipt = documentController.ProcessingMigrationReceipt;
        var busy = documentController.ProcessingMigrationBusy;
        var receiptVisible = receipt?.Status == ProcessingMigrationReceipt.Migrated ||
            (currentOld && receipt?.Status is ProcessingMigrationReceipt.Kept or ProcessingMigrationReceipt.RolledBack);
        var visible = busy || receiptVisible;
        ProcessingMigrationState.Visibility = visible ? Visibility.Visible : Visibility.Collapsed;
        ProcessingMigrationState.Text = busy ? Loc.Text("正在匹配原画面…") : receipt?.Status switch
        {
            ProcessingMigrationReceipt.Migrated => Loc.Text("已自动升级，原设置已保留。"),
            ProcessingMigrationReceipt.Kept => Loc.Text("画面差异较大，已保留旧版本。"),
            ProcessingMigrationReceipt.RolledBack => Loc.Text("已回退，保留旧版本。"),
            _ => ""
        };
        RollbackProcessingMigrationButton.Visibility = !busy && receipt?.Status == ProcessingMigrationReceipt.Migrated
            ? Visibility.Visible
            : Visibility.Collapsed;
        RollbackProcessingMigrationButton.IsEnabled = documentController.File != null && !busy &&
            !documentController.Exporting && !canvasController.Transform.Active &&
            !documentController.Interacting && documentController.EditGesture == null;
    }

    private async void RollbackProcessingMigrationClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.File == null || documentController.ProcessingMigrationBusy ||
            documentController.ProcessingMigrationReceipt?.Status != ProcessingMigrationReceipt.Migrated ||
            documentController.Exporting || canvasController.Transform.Active || documentController.Interacting ||
            documentController.EditGesture != null || documentController.CurrentEditRecord == null) return;
        if (MessageBox.Show(this, Loc.Text("将恢复迁移前的全部调整，之后的修改会被替换。"), Loc.Text("回到迁移前"),
            MessageBoxButton.YesNo, MessageBoxImage.Warning, MessageBoxResult.No) != MessageBoxResult.Yes) return;
        var path = documentController.File;
        var opened = documentController.OpenRevision;
        try
        {
            var outcome = await documentController.Persistence.RollbackProcessingMigrationAsync(
                path,
                FlushSaveEditsAsync,
                () => !documentController.Closing && documentController.File == path && documentController.OpenRevision == opened &&
                      !documentController.ProcessingMigrationBusy &&
                      documentController.ProcessingMigrationReceipt?.Status == ProcessingMigrationReceipt.Migrated &&
                      !documentController.Exporting && !canvasController.Transform.Active && !documentController.Interacting &&
                      documentController.EditGesture == null && documentController.CurrentEditRecord != null,
                canvasController.Transform.Active || documentController.EditGesture != null,
                FlushDeferredExternalEditsCheckIfNeeded);
            if (!outcome.Applied || outcome.Saved == null) return;
            documentController.ProcessingMigrationReceipt = outcome.Receipt;
            ApplyAdoptedEditToUi(outcome.Saved, outcome.PreviousRecord);
        }
        catch (Exception error)
        {
            if (!documentController.Closing && documentController.File == path && documentController.OpenRevision == opened)
                Report(error);
        }
    }
}
