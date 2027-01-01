using System.IO;
using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    internal BatchSelectionSession Collection => workspaceController.Collection;
    internal string? CollectionSourcePath => documentController.File;
    internal bool CollectionBusy => workspaceController.CollectionBusy(documentController.Closing, documentController.Exporting, inspectorController.TransferPreparing);
    internal bool CollectionHasExport => CurrentBatch != null;
    internal string? CollectionSourceID => workspaceController.CollectionSourceID(documentController.File, CurrentViewSource);

    private bool CommitCollectionInputs()
    {
        foreach (var row in ParameterRows(AdjustmentPanel).Where(row => row.IsVisible && row.IsEnabled))
            if (!row.Commit()) { row.Number.Focus(); return false; }
        return documentController.EditGesture == null;
    }

    private void OpenCollectionClicked(object sender, RoutedEventArgs e)
    {
        if (CollectionBusy) return;
        CancelCanvasProbeInputs();
        if (!CommitCollectionInputs()) return;
        if (Collection.CurrentID != null && (!ResolveTransformDraft() || !SaveEdits())) return;
        if (documentController.File != null) Collection.Add([documentController.File], documentController.File);
        Collection.ReturnToCollection();
        ShowCollection();
    }

    private void ShowCollection()
    {
        if (workspaceController.CollectionWindow == null)
        {
            var window = new BatchSelectionWindow(this) { IsEnabled = !UpdateInstallationActive };
            workspaceController.CollectionWindow = window;
            window.Closed += (_, _) => { workspaceController.CollectionWindow = null; };
        }
        workspaceController.CollectionWindow.Refresh(restorePosition: true);
        workspaceController.CollectionWindow.Show();
        workspaceController.CollectionWindow.Activate();
        RefreshControls();
    }

    internal void AddCollectionPhotos(IEnumerable<string> paths) => Collection.Add(paths, documentController.File);

    internal bool TryOpenSystemPhotos(IEnumerable<string> paths)
    {
        if (System.Windows.Interop.ComponentDispatcher.IsThreadModal || !IsEnabled || CollectionBusy ||
            documentController.EditGesture != null || RetrySave.Visibility == Visibility.Visible) return false;
        var photos = SystemPhotoOpen.Paths(paths).Where(path => File.Exists(path) && LibraryEntry.IsImage(path)).ToArray();
        if (photos.Length == 0) { SetStatus(() => Loc.Text("不是支持的图像文件"), true); return true; }
        if (WindowState == WindowState.Minimized) WindowState = WindowState.Normal;
        Show();
        Activate();
        if (photos.Length == 1)
        {
            CancelParameterInputs();
            if (!ResolveTransformDraft()) return true;
            if (!SaveEditsOrConfirmSwitchPhoto()) return false;
            OpenFile(photos[0]);
        }
        else
        {
            CancelCanvasProbeInputs();
            if (!CommitCollectionInputs()) return true;
            if (!ResolveTransformDraft()) return true;
            if (!SaveEdits()) return false;
            AddCollectionPhotos(photos);
            Collection.ReturnToCollection();
            ShowCollection();
        }
        return true;
    }

    internal bool EditCollectionPhoto(string id)
    {
        if (CollectionBusy || !CommitCollectionInputs()) return false;
        var photo = Collection.Photos.FirstOrDefault(photo => photo.ID == id);
        if (photo == null) return false;
        try
        {
            photo.Validate();
            var switchingPhoto = !StringComparer.OrdinalIgnoreCase.Equals(documentController.File, photo.Path);
            if (!ResolveTransformDraft() || !(switchingPhoto ? SaveEditsOrConfirmSwitchPhoto() : SaveEdits())) return false;
            if (!StringComparer.OrdinalIgnoreCase.Equals(documentController.File, photo.Path)) OpenFile(photo.Path);
            if (!StringComparer.OrdinalIgnoreCase.Equals(documentController.File, photo.Path) ||
                documentController.CurrentEditRecord == null ||
                !documentController.CurrentEditRecord.Identity.SameFile(photo.Identity)) return false;
            Collection.BeginEditing(id);
            workspaceController.CollectionWindow?.Hide();
            Activate();
            RefreshControls();
            return true;
        }
        catch (Exception error) { Report(error); return false; }
    }

    internal string? CollectionDraftFailure(string id)
    {
        var photo = Collection.Photos.FirstOrDefault(photo => photo.ID == id);
        if (photo == null || !StringComparer.OrdinalIgnoreCase.Equals(documentController.File, photo.Path)) return null;
        if (!HistoryTargetIsCurrent(photo.Path)) return SaveState.ToolTip as string ?? Loc.Text("请应用、放弃或跳过这张照片的草稿。");
        try
        {
            if (documentController.CurrentEditRecord == null || !documentController.CurrentEditRecord.Identity.SameFile(photo.Identity))
                throw new PhotoChangedException();
            return null;
        }
        catch (Exception error) { return error.Message; }
    }

    internal bool ResolveCollectionDraft(string id, bool apply)
    {
        var photo = Collection.Photos.FirstOrDefault(photo => photo.ID == id);
        if (photo == null || !StringComparer.OrdinalIgnoreCase.Equals(documentController.File, photo.Path)) return true;
        if (documentController.Closing || documentController.Exporting || workspaceController.AiJob.State.IsRunning) return false;
        if (apply)
        {
            if (!CommitCollectionInputs()) return false;
            if (canvasController.Transform.Active)
            {
                if (!canvasController.Transform.Dirty && !GeometryEditor.HasInvalidInput) CancelTransformDraft();
                else if (!ApplyTransformDraft()) return false;
            }
            return SaveEdits() && !documentController.EditDirty;
        }
        CancelParameterInputs();
        CancelEditGesture();
        if (canvasController.Transform.Active) CancelTransformDraft();
        return ReloadCurrentAdjustments() && CollectionDraftFailure(id) == null;
    }

    internal void CancelCollectionOperation()
    {
        ++inspectorController.TransferGeneration;
        inspectorController.TransferPreparing = false;
    }

    internal async Task SynchronizeCollection(Window owner)
    {
        if (CollectionBusy || !PrepareAdjustmentCommand() || documentController.File == null) return;
        var source = OriginalIdentity.Read(documentController.File);
        var targets = Collection.SynchronizationTargets(source.StableKey);
        if (targets.Count == 0) { MessageBox.Show(owner, Loc.Text("排除来源照片后没有可同步的目标。")); return; }
        AdjustmentPayload? payload = null;
        var scope = new AdjustmentScopeDialog(
            owner,
            Path.GetFileName(documentController.File) + " · " + Loc.Format("目标：{0} 张照片", targets.Count),
            selected =>
            {
                try { payload = CapturePresetAdjustments(selected); return null; }
                catch (Exception error) { return error.Message; }
            },
            "同步调整",
            "检查同步目标",
            documentController.Settings.IsHDREditing,
            PreviewAdjustmentPayload,
            AdjustmentSummaryLookName,
            CurrentTransferContext().SupportsHDRCameraDevelopment,
            CanTransferCaptureSharpening());
        if (scope.ShowDialog() != true || payload == null) return;
        try
        {
            var targetPaths = targets.Select(photo => photo.Path).ToArray();
            if (!await ResolveBatchContentChangedIfNeededAsync(targetPaths, owner))
                return;
            BeginTransferPrepare();
            var expected = targets.ToDictionary(photo => photo.Path, StringComparer.OrdinalIgnoreCase);
            var operation = await PrepareAdjustmentTargets(payload, targetPaths, AdjustmentHistoryAction.Synchronize, source, expected);
            if (!owner.IsVisible) return;
            if (operation == null) throw new InvalidOperationException(Loc.Text("照片或调整已变化，请重新检查。"));
            var initial = operation.Targets.Select(target => new AdjustmentOutcome(
                target.ID,
                target.Unchanged ? AdjustmentStatus.Unchanged : AdjustmentStatus.Blocked,
                Error: target.Error,
                RequiresHistoryDecision: target.Error != null)).ToArray();
            if (initial.Length == 0) return;
            var adopted = new Dictionary<string, Exception?>(StringComparer.OrdinalIgnoreCase);
            var session = TransferSession;
            AdjustmentResultDialog? dialog = null;
            dialog = new(
                owner,
                "同步调整",
                initial,
                true,
                skipping =>
                {
                    var results = AdoptAdjustmentOutcomes(session.Apply(operation, skipping), adopted);
                    Collection.RecordSynchronization(operation.ID, results.Any(result => result.Status == AdjustmentStatus.Applied));
                    ShowAdjustmentTransferNotices(operation, results, AdjustmentTransferNoticeOrigin.Dialog, CurrentAdoptedSuccessfully(results));
                    return results;
                },
                sourceSummary: Loc.Format("来源：{0} · {1} 项调整", Path.GetFileName(source.Path), new AdjustmentSummary(payload).Count),
                historyParts: () => session.Transactions.FirstOrDefault(transaction => transaction.ID == operation.ID)?.Parts ?? [],
                changeHistory: undo => RunAdjustmentHistory(operation.ID, null, undo, dialog!),
                payload: payload,
                lookName: AdjustmentSummaryLookName,
                resolveNotices: operation.EffectiveNotices,
                onInvalidateNotices: InvalidateDialogTransferNotices,
                onDisposeNotices: DisposeDialogTransferNotices);
            dialog.ShowDialog();
        }
        catch (Exception error)
        {
            if (owner.IsVisible) MessageBox.Show(owner, error.Message, Loc.Text("调整未应用"), MessageBoxButton.OK, MessageBoxImage.Information);
        }
        finally { workspaceController.CollectionWindow?.Refresh(); }
    }

    internal void ShowCollectionHistory(Window owner)
    {
        if (Collection.LastSynchronization is not { } id) return;
        AdjustmentHistoryDialog? dialog = null;
        dialog = new(
            owner,
            () => TransferSession.Transactions.Where(transaction => transaction.ID == id).ToArray(),
            (transaction, undo) => RunAdjustmentHistory(transaction, null, undo, dialog!));
        dialog.ShowDialog();
    }

    internal CollectionExportReview PrepareCollectionExport(IReadOnlyCollection<string> skipping, ExportFormat format, int? longEdge, string directory, OutputSharpening outputSharpening = OutputSharpening.Off, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, bool includeLocation = false, bool includeSerialNumbers = false, int jpegQuality = ExportJpegQuality.Default)
    {
        var activeEditStore = documentController.Persistence.EnsureStore();
        return new BatchSelectionExport(
            activeEditStore,
            documentController.BatchJournal,
            ResolveLook,
            path => RenderEngine.ValidateAIInput(path, workspaceController.AiPreference.DeviceID, appPaths: documentController.Paths, modelStore: workspaceController.AiModelManager?.Store),
            TransferSession.EditGeneration,
            documentController.Paths.CameraInputProfilesDirectory).Prepare(Collection, skipping, format, longEdge, directory, CollectionDraftFailure, outputSharpening, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers, jpegQuality);
    }

    internal async Task<CollectionExportReview?> PrepareCollectionExportAsync(IReadOnlyCollection<string> skipping, ExportFormat format, int? longEdge, string directory, OutputSharpening outputSharpening = OutputSharpening.Off, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, bool includeLocation = false, bool includeSerialNumbers = false, int jpegQuality = ExportJpegQuality.Default)
    {
        if (CollectionBusy) return null;
        var activeEditStore = documentController.Persistence.EnsureStore();
        var photos = Collection.SelectedPhotos.ToArray();
        var skipped = skipping.ToHashSet(StringComparer.Ordinal);
        var failures = photos.ToDictionary(photo => photo.ID, photo => CollectionDraftFailure(photo.ID));
        var generation = ++inspectorController.TransferGeneration;
        var opened = documentController.OpenRevision;
        var revision = documentController.EditRevision;
        var current = documentController.File;
        var device = workspaceController.AiPreference.DeviceID;
        var exporter = new BatchSelectionExport(
            activeEditStore,
            documentController.BatchJournal,
            ResolveLook,
            path => RenderEngine.ValidateAIInput(path, device, appPaths: documentController.Paths, modelStore: workspaceController.AiModelManager?.Store),
            TransferSession.EditGeneration,
            documentController.Paths.CameraInputProfilesDirectory);
        inspectorController.TransferPreparing = true;
        try
        {
            var activePaths = photos.Where(photo => !skipped.Contains(photo.ID)).Select(photo => photo.Path).ToArray();
            if (!await ResolveBatchContentChangedIfNeededAsync(
                    activePaths,
                    owner: workspaceController.CollectionWindow ?? (Window)this,
                    isCancelled: () => documentController.Closing || generation != inspectorController.TransferGeneration))
                return null;
            if (documentController.Closing || generation != inspectorController.TransferGeneration)
                return null;
            var result = await Task.Run(() => exporter.Prepare(photos, skipped, format, longEdge, directory, id => failures.GetValueOrDefault(id), outputSharpening, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers, jpegQuality));
            return !documentController.Closing && generation == inspectorController.TransferGeneration &&
                opened == documentController.OpenRevision && revision == documentController.EditRevision &&
                documentController.File == current &&
                photos.Select(photo => photo.ID).SequenceEqual(Collection.SelectedPhotos.Select(photo => photo.ID))
                ? result
                : null;
        }
        finally
        {
            if (generation == inspectorController.TransferGeneration) inspectorController.TransferPreparing = false;
        }
    }

    internal JpegSizeEstimate? EstimateCollectionJpegSize(
        IReadOnlyCollection<string> skipping,
        ExportFormat format,
        int? longEdge,
        int jpegQuality,
        ExportColorSpace colorSpace,
        CancellationToken cancellationToken)
    {
        if (!format.SupportsJpegSizeEstimation()) return null;
        var activeEditStore = documentController.Persistence.EnsureStore();
        var skipped = skipping.ToHashSet(StringComparer.Ordinal);
        var targets = Collection.SelectedPhotos.Where(photo => !skipped.Contains(photo.ID)).ToArray();
        if (targets.Length == 0) return null;

        ulong totalEstimated = 0, totalMin = 0, totalMax = 0;
        int lastW = 0, lastH = 0;
        bool anySample = false;
        foreach (var photo in targets)
        {
            if (cancellationToken.IsCancellationRequested) return null;
            var record = X3fModeReset.RepairLegacyNormalX3f(activeEditStore.ReadState(photo.Path, allowCloudDownload: true)).State;
            var settings = (record.Edit?.Settings ?? PhotoInput.PrepareDefaultSettings(photo.Path).Capture()).Restore();
            var dims = RenderEngine.ProbeNativeDimensions(photo.Path, settings);
            if (dims is not { } d) return null;
            var estimateInput = format.ResolveJpegSizeEstimateInput(settings.IsHDREditing, colorSpace);
            var est = RenderEngine.EstimateJpegFileSize(null, d.Width, d.Height, longEdge, jpegQuality, estimateInput.ColorSpace, estimateInput.IsHdr);
            if (est == null) return null;
            totalEstimated += est.EstimatedBytes;
            totalMin += est.MinBytes;
            totalMax += est.MaxBytes;
            lastW = est.OutputWidth;
            lastH = est.OutputHeight;
            anySample = anySample || est.UsedImageSample;
        }
        return new JpegSizeEstimate(lastW, lastH, totalEstimated, totalMin, totalMax, anySample);
    }

    internal async Task<BatchJob> FreezeCollectionExportAsync(CollectionExportReview review, bool autoStart = false, Action? beforeShowBatch = null, Action<string>? observeStage = null)
    {
        if (CollectionBusy) throw new InvalidOperationException(Loc.Text("请等待当前操作完成。"));
        if (CurrentBatch is { } running && running.SelectedCount > running.SucceededCount)
            throw new InvalidOperationException(Loc.Text("请先结束或完成当前导出任务。"));
        if (documentController.BatchWindow != null)
        {
            documentController.BatchWindow.Close();
            if (documentController.BatchWindow != null) throw new InvalidOperationException(Loc.Text("请先关闭当前任务窗口。"));
        }
        var activeEditStore = documentController.Persistence.EnsureStore();
        var selectionIDs = Collection.SelectedPhotos.Select(photo => photo.ID).ToList();
        var failures = review.Rows.ToDictionary(row => row.Photo.ID, row => CollectionDraftFailure(row.Photo.ID));
        var generation = ++inspectorController.TransferGeneration;
        var opened = documentController.OpenRevision;
        var revision = documentController.EditRevision;
        var current = documentController.File;
        var device = workspaceController.AiPreference.DeviceID;
        var aiBackend = RequestedAIBackend;
        var exporter = new BatchSelectionExport(
            activeEditStore,
            documentController.BatchJournal,
            ResolveLook,
            path => RenderEngine.ValidateAIInput(path, device, appPaths: documentController.Paths, modelStore: workspaceController.AiModelManager?.Store),
            TransferSession.EditGeneration,
            documentController.Paths.CameraInputProfilesDirectory);
        inspectorController.TransferPreparing = true;
        try
        {
            var job = await exporter.FreezeAsync(review, selectionIDs, id => failures.GetValueOrDefault(id), validateBeforeCommit: () =>
            {
                if (documentController.Closing || documentController.Exporting || UpdateInstallationActive ||
                    generation != inspectorController.TransferGeneration || opened != documentController.OpenRevision ||
                    revision != documentController.EditRevision || documentController.File != current ||
                    !Collection.SelectedPhotos.Select(photo => photo.ID).SequenceEqual(selectionIDs) ||
                    review.Rows.Any(row => CollectionDraftFailure(row.Photo.ID) != null))
                    throw new InvalidOperationException(Loc.Text("照片选择已变化，请重新检查。"));
            }, aiBackend: aiBackend, aiDeviceID: device, observeStage: observeStage);
            documentController.PreviousBatch = job;
            beforeShowBatch?.Invoke();
            ShowBatch(job, autoStart);
            return job;
        }
        finally
        {
            if (generation == inspectorController.TransferGeneration) inspectorController.TransferPreparing = false;
        }
    }

    internal void ViewCollectionExport() => ShowBatchClicked(this, new());
}
