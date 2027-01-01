using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Threading;

namespace RawLab.Windows;

public partial class MainWindow
{
    private readonly DispatcherTimer editSaveTimer = new() { Interval = TimeSpan.FromMilliseconds(400) };
    private readonly DispatcherTimer editNoticeTimer = new() { Interval = TimeSpan.FromSeconds(3) };
    private bool LookAvailable =>
        (!documentController.Settings.RequiresLutFile || documentController.Lut != null) &&
        previewController.LookAvailability.IsAvailable(documentController.Settings.IsHDREditing, documentController.Lut);
    private BatchJob? CurrentBatch => documentController.CurrentBatch;

    private RenderEngine CreateRenderEngine(int gpuMode = 1, int? aiBackend = null, string aiDeviceID = "") =>
        previewController.CreateRenderEngine(
            documentController.Paths,
            ResolveAIModelDirectory(),
            workspaceController.AiDiagnostics,
            gpuMode: gpuMode,
            aiBackend: aiBackend,
            aiDeviceID: aiDeviceID);

    private RenderEngine EnsureRenderEngine(int gpuMode, string aiDeviceID) =>
        previewController.EnsureRenderEngine(
            documentController.Paths,
            ResolveAIModelDirectory(),
            workspaceController.AiDiagnostics,
            gpuMode,
            aiDeviceID);

    private void InitializeEditWorkflow()
    {
        editSaveTimer.Tick += (_, _) => { editSaveTimer.Stop(); EnqueueSaveEdits(); };
        editNoticeTimer.Tick += (_, _) =>
        {
            editNoticeTimer.Stop();
            if (RetrySave.Visibility != Visibility.Visible)
            {
                SaveState.Text = "";
                documentController.SaveNoticeKey = null;
            }
        };
        Deactivated += (_, _) =>
        {
            if (inspectorController.QuickPreset.Phase == QuickPresetPhase.Preparing) CancelQuickPreset();
            if (workspaceController.PreservingUpdateNavigation || unsavedDeparturePromptActive || documentController.Closing) return;
            CancelAutoAdjust();
            ExitMaskLayerIsolation(reschedule: true);
            if (!OwnedWindows.OfType<AdjustmentPresetLibraryDialog>().Any(window => window.IsVisible)) CancelParameterInputs();
            CancelEditGesture();
            EnqueueSaveEdits();
        };
        try
        {
            var initialStore = documentController.Persistence.EnsureStore();
            StartStoreBackgroundMaintenance(initialStore, takeRecoveryNotice: true);
        }
        catch (Exception error) { SetSaveNotice("无法读取调整记录", AdjustmentTransferPresentation.Detail(error), true); }
        try { documentController.PreviousBatch = documentController.BatchJournal.Load(); }
        catch (Exception error)
        {
            documentController.UpdateJournalLoadFailed = true;
            Report(new IOException(Loc.Format("无法读取上次批量任务：{0}", AdjustmentTransferPresentation.Detail(error)), error));
        }
        if (documentController.BatchJournal.LastQuarantinedPath is { } quarantinedBatch)
            Report(new IOException(Loc.Format("已将损坏的上次批量任务记录移出为：{0}", Path.GetFileName(quarantinedBatch))));
        RefreshBatchNotice();
        UpdateBusy();
        InitializeAdjustmentHistory();
        StartExternalStoreWatcher();
    }

    private void MarkEdited() => MarkEditedCore(false);

    private void MarkEditedCore(bool clearMigrationReceipt)
    {
        CancelAutoAdjust();
        documentController.MarkEdited(
            clearMigrationReceipt,
            CancelProcessingMigration,
            () => { if (inspectorController.QuickPreset.Phase == QuickPresetPhase.Preparing) CancelQuickPreset(); },
            ClearTransferNoticesOnUserEdit,
            () =>
            {
                if (RetrySave.Visibility != Visibility.Visible)
                {
                    SaveState.Text = "";
                    documentController.SaveNoticeKey = null;
                }
            },
            () => editSaveTimer.Stop(),
            () => EnqueueSaveEditsCore(clearMigrationReceipt));
    }

    private void EnqueueSaveEdits() => _ = EnqueueSaveEditsCore(false);

    private Task<bool> EnqueueSaveEditsCore(bool clearMigrationReceipt) =>
        documentController.EnqueueSaveEditsAsync(
            clearMigrationReceipt,
            () => editSaveTimer.Stop(),
            () => CurrentOrReadViewSource(),
            inspectorController.LookLibrary,
            OnEditSaveApplied,
            OnEditSaveFailed,
            FlushDeferredExternalEditsCheckIfNeeded,
            SetSaveNotice);

    private void OnEditSaveApplied(EditSaveSuccess success)
    {
        RecordRecentLook(success.PreviousLook, success.Saved.Edit?.Look);
        if (workspaceController.AcceptedPhotoPreviewResources is { } resources) CacheCurrentPhotoPreview(resources);
        if (success.IsCurrentRevision)
        {
            if (success.ClearReceiptApplied) ClearProcessingMigrationReceiptState();
            SetSaveNotice("调整已保存", "", false);
        }
    }

    private void OnEditSaveFailed(EditSaveFailure failure)
    {
        if (failure.ShouldShowNotice)
            SetSaveNotice("调整未保存 · 重试", AdjustmentTransferPresentation.Detail(failure.Error), true);
    }

    private Task<bool> FlushSaveEditsAsync() =>
        documentController.FlushSaveEditsAsync(
            () => editSaveTimer.Stop(),
            () => CurrentOrReadViewSource(),
            inspectorController.LookLibrary,
            OnEditSaveApplied,
            OnEditSaveFailed,
            FlushDeferredExternalEditsCheckIfNeeded);

    private bool SaveEdits() => SaveEditsCore(false);

    private bool SaveEditsCore(bool clearMigrationReceipt) =>
        documentController.SaveEditsSync(
            clearMigrationReceipt,
            () => editSaveTimer.Stop(),
            () => CurrentOrReadViewSource(),
            inspectorController.LookLibrary,
            OnEditSaveApplied,
            OnEditSaveFailed,
            FlushDeferredExternalEditsCheckIfNeeded,
            SetSaveNotice);

    private AdjustmentOutcome CommitResetEdit(AdjustmentSnapshot snapshot) =>
        documentController.CommitResetEdit(
            snapshot,
            () => CurrentOrReadViewSource(),
            inspectorController.LookLibrary,
            OnEditSaveApplied,
            OnEditSaveFailed,
            FlushDeferredExternalEditsCheckIfNeeded);

    private SavedEdit CaptureCurrentEdit() =>
        documentController.CaptureCurrentEdit(() => CurrentOrReadViewSource(), inspectorController.LookLibrary);

    private EditorResetContext CurrentResetContext() => new(
        documentController.Lut,
        canvasController.TransformGeneration,
        canvasController.Transform.Active
            ? new(canvasController.Transform.Tool, canvasController.Transform.Geometry, canvasController.Transform.Lens)
            : null,
        canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry && GeometryEditor.HasInvalidInput,
        documentController.OpenBaselineCaptureSharpening);

    internal EditorResetTransaction? PrepareReset(EditorResetScope scope) =>
        documentController.PrepareReset(scope, () => CurrentOrReadViewSource(), inspectorController.LookLibrary, CurrentResetContext());

    internal bool CommitReset(EditorResetTransaction prepared, long expectedRevision) =>
        documentController.CommitReset(
            prepared,
            expectedRevision,
            () => CurrentOrReadViewSource(),
            inspectorController.LookLibrary,
            CurrentResetContext(),
            (current, candidate) =>
            {
                if (prepared.TargetsDraft)
                {
                    canvasController.Transform.Update(candidate.Settings.Geometry ?? new(), candidate.Settings.Lens ?? new());
                    ++canvasController.TransformGeneration;
                    canvasController.TransformPreviewReady = false;
                    documentController.Interacting = false;
                    if (canvasController.Transform.Tool == TransformTool.Geometry) GeometryEditor.Begin(canvasController.Transform.Geometry);
                    RefreshCropDraft();
                    RefreshControls();
                    Schedule();
                    return;
                }
                var (settings, lut) = (documentController.Settings, documentController.Lut);
                documentController.Settings = candidate.Settings.Restore();
                if (prepared.Scope.Kind is EditorResetKind.LocalMasks or EditorResetKind.All)
                    subjectMask?.ClearStackFullNotice();
                SyncMaskLayerIsolation(allowReschedule: false);
                if (EditorAdjustmentRules.ResetsAI(prepared.Scope)) ResetAITask();
                if (candidate.Look != current.Look)
                {
                    documentController.Lut = documentController.ResolveLook(candidate, inspectorController.LookLibrary);
                }
                documentController.Interacting = false;
                MarkEditedCore(EditorAdjustmentRules.ClearsMigrationReceipt(prepared.Scope));
                RefreshControls();
                if (!documentController.OnlyMasksChangedFrom(settings, lut) || !previewController.CoversMaskChange(PreviewHost)) Schedule();
            });

    internal string? CurrentLookIdentity() =>
        documentController.CurrentLookIdentity(inspectorController.LookLibrary);

    internal void SaveSettingsCopy(string input, AdjustmentSnapshot snapshot, string? look) =>
        SaveSettingsCopies([input], snapshot, look);

    internal void SaveSettingsCopies(IEnumerable<string> inputs, AdjustmentSnapshot snapshot, string? look) =>
        documentController.Persistence.EnsureStore().Save(inputs, snapshot, look);

    private void RestoreEdits(
        string input,
        PhotoIdentityResolution? preResolved = null,
        Exception? preResolvedError = null)
    {
        var (_, hasSaved) = documentController.ApplyRestoredEdits(
            input,
            inspectorController.LookLibrary,
            ConfirmResetUnusableRecord,
            ConfirmContentChangedOnOpen,
            preResolved,
            preResolvedError);
        if (documentController.Settings.MasterRecipeID == null && inspectorController.EnsureLookEntryForPath(documentController.Lut))
            BuildFilms();
        if (hasSaved) SetSaveNotice("已恢复上次调整", "", false);
        else if (RetrySave.Visibility != Visibility.Visible)
        {
            SaveState.Text = "";
            documentController.SaveNoticeKey = null;
        }
    }

    private bool ConfirmResetUnusableRecord(string input, Exception error)
    {
        if (documentController.ConfirmUnusableRecordReset != null) return documentController.ConfirmUnusableRecordReset(input, error);
        if (!IsLoaded || !IsVisible) return false;
        var message = Path.GetFileName(input) + "\n\n" + AdjustmentTransferPresentation.Detail(error) + "\n\n" +
            Loc.Text("恢复当前照片的全部调整，不改写原始照片。");
        var dialog = new Window
        {
            Title = Loc.Text("无法读取调整记录"),
            Owner = this,
            Width = 520,
            MaxHeight = Math.Max(240, ActualHeight - 80),
            SizeToContent = SizeToContent.Height,
            ResizeMode = ResizeMode.NoResize,
            ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.CenterOwner
        };
        AutomationProperties.SetAutomationId(dialog, "editor.reset.unusable");
        KeyboardNavigation.SetTabNavigation(dialog, KeyboardNavigationMode.Cycle);
        var grid = new Grid { Margin = new Thickness(24) };
        grid.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.Children.Add(new ScrollViewer
        {
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            Content = new TextBlock { Text = message, TextWrapping = TextWrapping.Wrap }
        });
        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 16, 0, 0) };
        var cancel = new Button { Content = Loc.Text("取消"), IsCancel = true, IsDefault = true };
        cancel.Click += (_, _) => dialog.DialogResult = false;
        var reset = new Button { Content = Loc.Text("重置全部调整"), Margin = new Thickness(8, 0, 0, 0) };
        reset.Click += (_, _) => dialog.DialogResult = true;
        actions.Children.Add(cancel);
        actions.Children.Add(reset);
        Grid.SetRow(actions, 1);
        grid.Children.Add(actions);
        dialog.Content = grid;
        var focus = Keyboard.FocusedElement;
        var confirmed = dialog.ShowDialog() == true;
        if (focus is UIElement control && control.IsVisible) control.Focus();
        return confirmed;
    }

    private void RefreshSaveNotice()
    {
        if (documentController.SaveNoticeKey != null) SaveState.Text = Loc.Text(documentController.SaveNoticeKey);
    }

    private void SetSaveNotice(string key, string detail, bool failed)
    {
        lastSaveFailureDetail = failed ? detail : null;
        documentController.SaveNoticeKey = key;
        SaveState.Text = Loc.Text(key);
        SaveState.ToolTip = detail;
        SaveState.SetResourceReference(TextBlock.ForegroundProperty, failed ? "ErrorForeground" : "Muted");
        RetrySave.Visibility = failed ? Visibility.Visible : Visibility.Collapsed;
        editNoticeTimer.Stop();
        if (!failed) editNoticeTimer.Start();
    }

    private void RetrySaveClicked(object sender, RoutedEventArgs e)
    {
        try
        {
            if (documentController.File != null && documentController.CurrentEditRecord is { } record)
            {
                var diskIdentity = OriginalIdentity.Read(documentController.File);
                previewController.ViewSourceState.ApplyProbeResult(documentController.File, documentController.OpenRevision, diskIdentity);
                if (!diskIdentity.SameFile(record.Identity))
                {
                    if (MessageBox.Show(this, Loc.Text("原始文件已被替换。是否放弃未保存的调整并重新打开照片？"),
                        "RawLab", MessageBoxButton.YesNo, MessageBoxImage.Question, MessageBoxResult.No) == MessageBoxResult.Yes)
                        ReloadCurrentAdjustments();
                    return;
                }
            }
        }
        catch (Exception error) { ShowAdjustmentError(error); return; }
        if (canvasController.TransformSaveFailed && canvasController.Transform.Active) { ApplyTransformDraft(); return; }
        if (documentController.EditDirty) { EnqueueSaveEdits(); return; }
        try
        {
            var rebound = new EditStore(documentController.Paths.EditsDirectory);
            documentController.Persistence.RebindStore(rebound);
            StartStoreBackgroundMaintenance(rebound, takeRecoveryNotice: true);
            SetSaveNotice("调整记录可用", "", false);
        }
        catch (Exception error) { SetSaveNotice("无法读取调整记录", AdjustmentTransferPresentation.Detail(error), true); }
    }

    private void BatchExportClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.File == null || AIBlocksOutput || !documentController.ExactReady ||
            previewController.Scheduler.Busy || documentController.Exporting || documentController.BatchWindow?.Busy == true || !LookAvailable) return;
        var previous = CurrentBatch;
        if (previous is { Started: true } && previous.SucceededCount < previous.SelectedCount)
        {
            var answer = MessageBox.Show(this, Loc.Text("继续查看上次任务，或保留已导出文件并新建任务。"),
                Loc.Text("上次批量任务尚未完成"), MessageBoxButton.YesNoCancel, MessageBoxImage.Question);
            if (answer == MessageBoxResult.Cancel) return;
            if (answer == MessageBoxResult.Yes) { ShowBatchClicked(sender, e); return; }
        }
        try
        {
            if (documentController.BatchWindow != null)
            {
                documentController.BatchWindow.Close();
                if (documentController.BatchWindow?.IsVisible == true) return;
                documentController.BatchWindow = null;
            }
            if (previous != null) documentController.BatchJournal.Discard(previous);
            if (!documentController.Settings.IsHDREditing &&
                !PhotoInput.IsRaster(documentController.File) &&
                !PhotoInput.IsX3f(documentController.File) &&
                documentController.Settings.Processing.SupportsRawFrontEndV4 &&
                documentController.Settings.InputProfile is { IsDcpFile: true } activeIp)
            {
                CameraInputProfileStore.VerifiedPath(activeIp, documentController.Paths.CameraInputProfilesDirectory);
            }
            var job = BatchJob.Create(
                documentController.File,
                documentController.Settings.Capture(),
                documentController.Settings.IsHDREditing ? null : documentController.Lut,
                LookTitle);
            job.SourceIsProRAW = previewController.HdrSource?.IsProRAW == true;
            job.SourceSupportsCameraHDR = previewController.HdrSource?.IsCameraRaw == true;
            job.AIBackend = RequestedAIBackend;
            job.AIDeviceID = workspaceController.AiPreference.DeviceID;
            documentController.BatchJournal.FreezeLook(job);
            documentController.BatchJournal.Save(job);
            documentController.PreviousBatch = job;
            ShowBatch(job);
        }
        catch (Exception error) { Report(error); }
    }

    private void ShowBatchClicked(object sender, RoutedEventArgs e)
    {
        if (CurrentBatch == null) return;
        if (CurrentBatch.Mode != BatchJob.PerTargetFrozen && !ResolveTransformDraft()) return;
        if (documentController.BatchWindow != null) { documentController.BatchWindow.Activate(); return; }
        if (documentController.PreviousBatch != null) ShowBatch(documentController.PreviousBatch);
    }

    private void ShowBatch(BatchJob job, bool autoStart = false)
    {
        CancelAutoAdjust();
        var window = new BatchExportWindow(
            job,
            documentController.BatchJournal,
            backend => CreateRenderEngine(aiBackend: backend, aiDeviceID: job.AIDeviceID),
            workspaceController.AiDiagnostics,
            documentController.EditStore is { } store ? new BatchHDRPreparation(store, saved => ResolveLook(saved)) : null,
            documentController.Paths)
        {
            Owner = this,
            IsEnabled = !UpdateInstallationActive,
            BeforeStartContentCheckAsync = (targetPaths, hostWindow, token) =>
                ResolveBatchContentChangedIfNeededAsync(targetPaths, hostWindow, () => token.IsCancellationRequested)
        };
        documentController.BatchWindow = window;
        window.RunCompleted += (before, after, runFailedCount) =>
        {
            var succeeded = Math.Clamp(after.SucceededCount - before.SucceededCount, 0, UsageAnalytics.MaxCount);
            var failed = Math.Clamp(runFailedCount, 0, UsageAnalytics.MaxCount);
            var outcome = after.Interrupted ? BatchOutcome.Interrupted : after.Cancelled ? BatchOutcome.Cancelled :
                failed > 0 || after.FailedCount > 0 ? BatchOutcome.Partial : BatchOutcome.Completed;
            documentController.UsageAnalytics.Record(new BatchExportCompletedEvent(outcome, succeeded, failed));
            documentController.DiagnosticSession.RecordBreadcrumb(
                "batch",
                "batchExportCompleted",
                "Batch export reached terminal state",
                new()
                {
                    ["outcome"] = outcome.ToString(),
                    ["succeeded"] = succeeded.ToString(),
                    ["failed"] = failed.ToString(),
                });
        };
        window.BusyChanged += active =>
        {
            var closeFailed = !active && documentController.Closing && window.CloseFailed;
            if (closeFailed) { RecoverFailedClose(window); return; }
            if (!active && !documentController.Exporting && !documentController.Closing) ResumePreview();
            RefreshControls();
            RefreshBatchNotice();
            if (!active && documentController.Closing && previewController.Scheduler.Active == null) FinishClose();
        };
        window.Closed += (_, _) =>
        {
            documentController.PreviousBatch = window.Discarded ? null : window.Job;
            if (documentController.BatchWindow == window) documentController.BatchWindow = null;
            RefreshBatchNotice();
            UpdateBusy();
        };
        window.Show();
        RefreshBatchNotice();
        UpdateBusy();
        if (autoStart) _ = window.StartExecution();
    }

    private void RecoverFailedClose(BatchExportWindow window)
    {
        documentController.Closing = false;
        IsEnabled = true;
        if (Application.Current is App app) app.SetSystemPhotoAdmission(true);
        ResumePreview();
        QueueThumbnailRefresh();
        RefreshControls();
        RefreshBatchNotice();
        SetStatus(window.Job.Error ?? Loc.Text("任务未保存。"), true);
    }

    private void RefreshBatchNotice()
    {
        var job = CurrentBatch;
        BatchNotice.Visibility = job is { Started: true } && job.SucceededCount < job.SelectedCount ? Visibility.Visible : Visibility.Collapsed;
        ViewBatchMenu.IsEnabled = job != null;
    }
}
