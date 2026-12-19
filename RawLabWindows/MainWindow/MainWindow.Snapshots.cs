using System.IO;
using System.Windows;
using System.Windows.Controls;
using Microsoft.Win32;

namespace RawLab.Windows;

public partial class MainWindow
{
    private IReadOnlyList<EditSnapshotEntry> editSnapshots = [];
    private IReadOnlyList<QuarantinedSnapshot> quarantinedSnapshots = [];
    private string? snapshotLoadError;
    private string? snapshotActionError;

    internal IReadOnlyList<EditSnapshotEntry> EditSnapshotsForTests => editSnapshots;
    internal IReadOnlyList<QuarantinedSnapshot> QuarantinedSnapshotsForTests => quarantinedSnapshots;
    internal string? SnapshotLoadErrorForTests => snapshotLoadError;
    internal string? SnapshotActionErrorForTests => snapshotActionError;
    internal EditSnapshotRendition CurrentSnapshotRendition =>
        documentController.Settings.IsHDREditing ? EditSnapshotRendition.Hdr : EditSnapshotRendition.Sdr;
    internal bool IsReferenceViewActive => previewController.IsReferenceViewActive;
    internal RenderedImage? ReferenceFrameForTests => previewController.ReferenceFrame;
    internal ReferenceSourceKind? ReferenceSourceForTests => previewController.ReferenceSource;
    internal bool ReferenceLoadingForTests => previewController.ReferenceLoading;
    internal string? ReferenceErrorForTests => previewController.ReferenceError;

    internal bool CanCreateEditSnapshot =>
        documentController.File != null &&
        !documentController.Exporting &&
        !documentController.Closing &&
        !workspaceController.AiJob.State.IsRunning &&
        !canvasController.Transform.Active &&
        !IsAgentTakeoverLocked &&
        LookAvailable;

    internal bool CanApplyEditSnapshot =>
        documentController.File != null &&
        !documentController.Exporting &&
        !documentController.Closing &&
        !workspaceController.AiJob.State.IsRunning &&
        !inspectorController.TransferPreparing &&
        !canvasController.Transform.Active &&
        !IsAgentTakeoverLocked;

    internal string ReferenceDisplayTitle => previewController.ReferenceSource switch
    {
        { Kind: ReferenceSourceKindType.FolderPhoto, Path: { } path } =>
            Loc.Format("参考 · {0}", Path.GetFileName(path)),
        { Kind: ReferenceSourceKindType.ExternalImage, Path: { } path } =>
            Loc.Format("外部参考 · {0}", Path.GetFileName(path)),
        { Kind: ReferenceSourceKindType.Snapshot, SnapshotName: { } name } =>
            Loc.Format("快照 · {0}", name),
        _ => Loc.Text("参考图"),
    };

    internal void ReloadEditSnapshots()
    {
        var file = documentController.File;
        if (file == null)
        {
            editSnapshots = [];
            quarantinedSnapshots = [];
            snapshotLoadError = null;
            return;
        }
        try
        {
            var store = documentController.Persistence.EnsureStore();
            if (!store.IsNativeSqliteBacked)
            {
                editSnapshots = [];
                quarantinedSnapshots = [];
                snapshotLoadError = Loc.Text("当前存储不支持调色快照。");
                return;
            }
            var list = store.ListSnapshots(file, CurrentSnapshotRendition);
            editSnapshots = list.Snapshots;
            quarantinedSnapshots = list.Quarantined;
            snapshotLoadError = null;

            if (previewController.ReferenceSource is { Kind: ReferenceSourceKindType.Snapshot, SnapshotId: { } refId, SnapshotName: var refName })
            {
                var matched = list.Snapshots.FirstOrDefault(s => s.SnapshotId == refId);
                if (matched != null)
                {
                    if (!string.Equals(matched.Name, refName, StringComparison.Ordinal))
                    {
                        previewController.View.SelectReference(ReferenceSourceKind.Snapshot(refId, matched.Name));
                        RefreshPhotoLabels();
                    }
                }
                else
                {
                    ClearReferenceView(evictCache: true);
                }
            }
        }
        catch (Exception error)
        {
            editSnapshots = [];
            quarantinedSnapshots = [];
            snapshotLoadError = FormatSnapshotError(error);
        }
    }

    internal EditSnapshotEntry? CreateEditSnapshot(string name)
    {
        if (!CanCreateEditSnapshot || documentController.File is not { } file)
            return null;

        CancelCanvasProbeInputs();
        foreach (var row in ParameterRows(AdjustmentPanel).Where(row => row.IsVisible && row.IsEnabled))
        {
            if (row.Commit()) continue;
            row.Number.Focus();
            return null;
        }
        if (documentController.EditGesture != null) return null;
        if (!SaveEdits()) return null;

        try
        {
            var store = documentController.Persistence.EnsureStore();
            var rendition = CurrentSnapshotRendition;
            var edit = CaptureCurrentEdit();
            var created = store.CreateSnapshot(file, rendition, name, edit, schemaVersion: 23);
            snapshotActionError = null;
            ReloadEditSnapshots();
            SetSaveNotice("已保存调色快照", "", false);
            return created;
        }
        catch (Exception error)
        {
            snapshotActionError = FormatSnapshotError(error);
            return null;
        }
    }

    internal EditSnapshotEntry? RenameEditSnapshot(EditSnapshotEntry snapshot, string newName)
    {
        try
        {
            var store = documentController.Persistence.EnsureStore();
            var updated = store.RenameSnapshot(snapshot.SnapshotId, newName);
            if (previewController.ReferenceSource is { Kind: ReferenceSourceKindType.Snapshot, SnapshotId: { } refId } &&
                refId == updated.SnapshotId)
            {
                previewController.View.SelectReference(ReferenceSourceKind.Snapshot(refId, updated.Name));
                RefreshPhotoLabels();
            }
            snapshotActionError = null;
            ReloadEditSnapshots();
            return updated;
        }
        catch (Exception error)
        {
            snapshotActionError = FormatSnapshotError(error);
            return null;
        }
    }

    internal bool DeleteEditSnapshot(EditSnapshotEntry snapshot)
    {
        try
        {
            var store = documentController.Persistence.EnsureStore();
            var deleted = store.DeleteSnapshot(snapshot.SnapshotId);
            if (previewController.ReferenceSource is { Kind: ReferenceSourceKindType.Snapshot, SnapshotId: { } refId } &&
                refId == snapshot.SnapshotId)
            {
                ClearReferenceView(evictCache: true);
            }
            snapshotActionError = null;
            ReloadEditSnapshots();
            return deleted;
        }
        catch (Exception error)
        {
            snapshotActionError = FormatSnapshotError(error);
            return false;
        }
    }

    internal bool DeleteQuarantinedEditSnapshot(QuarantinedSnapshot snapshot)
    {
        try
        {
            var store = documentController.Persistence.EnsureStore();
            var deleted = store.DeleteSnapshot(snapshot.SnapshotId);
            snapshotActionError = null;
            ReloadEditSnapshots();
            return deleted;
        }
        catch (Exception error)
        {
            snapshotActionError = FormatSnapshotError(error);
            return false;
        }
    }

    internal bool ApplyEditSnapshot(EditSnapshotEntry snapshot)
    {
        if (!CanApplyEditSnapshot || documentController.File is not { } file)
            return false;
        if (!PrepareAdjustmentCommand())
            return false;

        if (snapshot.Rendition != CurrentSnapshotRendition)
        {
            snapshotActionError = Loc.Text("快照与当前编辑模式（SDR/HDR）不匹配。");
            return false;
        }

        try
        {
            var store = documentController.Persistence.EnsureStore();
            var identity = CurrentOrReadViewSource();
            var expected = documentController.CurrentEditRecord;
            if (expected == null || !StringComparer.OrdinalIgnoreCase.Equals(expected.Identity.Path, file))
                expected = store.ReadState(identity);
            if (!identity.SameFile(expected.Identity))
                throw new PhotoChangedException();

            var targetEdit = snapshot.DecodeSavedEdit(expected.Identity);
            if (snapshot.Rendition == EditSnapshotRendition.Hdr)
            {
                if (previewController.HdrSource == null)
                    throw new HDRModeException(HDRModeFailure.UnsupportedSource);
                var restoredHdr = targetEdit.Settings.Restore();
                restoredHdr.RequireActiveHDRDecodeVersion(previewController.HdrSource is { IsCameraRaw: true, IsProRAW: true });
            }
            else
            {
                // Dormant HDR preservation (G5): SDR snapshot apply never clobbers dormant HDR settings.
                var dormantHdr = expected.Edit?.Settings.HDR ?? documentController.Settings.HDR;
                var targetSettings = targetEdit.Settings with
                {
                    HDR = dormantHdr != null ? dormantHdr with { Mode = HDRMode.Sdr } : null
                };
                if (!PhotoInput.IsRaster(file) &&
                    (targetSettings.AsShotTemperature == null || targetSettings.AsShotTint == null) &&
                    documentController.Settings.AsShot is { } wb)
                {
                    var resolved = targetSettings.Restore();
                    resolved.ResolveWhiteBalance(wb);
                    targetSettings = resolved.Capture();
                }
                targetEdit = targetEdit with { Settings = targetSettings };
            }

            var outcome = TransferSession.ApplySnapshotOperation(
                expected,
                targetEdit,
                snapshot.Name,
                preserveDormantHdr: true);
            if (outcome.Status is not (AdjustmentStatus.Applied or AdjustmentStatus.Unchanged))
                throw outcome.Error ?? new AdjustmentOperationExpiredException();

            var adopted = new Dictionary<string, Exception?>(StringComparer.OrdinalIgnoreCase);
            var results = AdoptAdjustmentOutcomes([outcome], adopted);
            if (results.FirstOrDefault(o => o.Error != null) is { Error: { } adoptError })
                throw adoptError;

            ClearExternalReloadOnSourceChange();
            snapshotActionError = null;
            if (outcome.Status == AdjustmentStatus.Applied)
            {
                SetSaveNotice("已应用调色快照", "", false);
                QueueThumbnailRefresh();
            }
            return true;
        }
        catch (Exception error)
        {
            snapshotActionError = FormatSnapshotError(error);
            return false;
        }
    }

    internal IReadOnlyList<string> ActiveFolderReferenceCandidates()
    {
        if (documentController.File is not { } current)
            return [];
        var ordered = workspaceController.FolderPhotoOrder;
        if (ordered.Count > 0)
        {
            var filtered = ordered
                .Where(p => !StringComparer.OrdinalIgnoreCase.Equals(p, current) && LibraryEntry.IsDirectoryImageCandidate(p))
                .ToArray();
            if (filtered.Length > 0) return filtered;
        }
        var dir = Path.GetDirectoryName(current);
        if (string.IsNullOrWhiteSpace(dir) || !Directory.Exists(dir))
            return [];
        try
        {
            return new DirectoryInfo(dir).EnumerateFiles()
                .Where(child => (child.Attributes & (FileAttributes.Hidden | FileAttributes.ReparsePoint)) == 0)
                .Where(child => LibraryEntry.IsDirectoryImageCandidate(child.FullName) && !StringComparer.OrdinalIgnoreCase.Equals(child.FullName, current))
                .OrderBy(child => child.Name, StringComparer.OrdinalIgnoreCase)
                .Select(child => child.FullName)
                .ToArray();
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            return [];
        }
    }

    internal void PinFolderReferencePhoto(string path, int? edge = null) =>
        PinReferencePhoto(path, ReferenceSourceKind.FolderPhoto(path), readSavedEdits: true, edge: edge);

    internal void PinExternalReferenceImage(string path, int? edge = null) =>
        PinReferencePhoto(path, ReferenceSourceKind.ExternalImage(path), readSavedEdits: false, edge: edge);

    internal void PinSnapshotReference(EditSnapshotEntry snapshot, int? edge = null)
    {
        if (documentController.File is not { } file || canvasController.Transform.Active)
            return;

        CancelViewingInput();
        var generation = previewController.AdvanceReferenceGeneration();
        var kind = ReferenceSourceKind.Snapshot(snapshot.SnapshotId, snapshot.Name);
        previewController.View.SelectReference(kind);
        previewController.ReferenceFrame = null;
        previewController.ReferenceLoading = true;
        previewController.ReferenceError = null;
        previewController.ReferenceGeometrySettings = null;
        previewController.ReferenceSourceSize = null;
        RefreshReferenceViewUi();

        Adjustments snapSettings;
        string? snapLut;
        try
        {
            var identity = CurrentOrReadViewSource();
            var savedEdit = snapshot.DecodeSavedEdit(identity);
            snapSettings = savedEdit.Settings.Restore();
            snapSettings.AIDenoiseEnabled = false;
            snapSettings.HDRCameraAIEnabled = false;
            snapLut = snapSettings.IsHDREditing ? null : ResolveLook(savedEdit);
        }
        catch (Exception error)
        {
            previewController.ReferenceLoading = false;
            previewController.ReferenceError = FormatSnapshotError(error);
            RefreshReferenceViewUi();
            return;
        }

        var openRevision = documentController.OpenRevision;
        var targetEdge = edge ?? Math.Max(800, previewController.PreviewLongEdge);
        var gpuMode = RequestedGpuMode;
        var appPaths = documentController.Paths;
        var modelDir = ResolveAIModelDirectory();
        var aiDiag = workspaceController.AiDiagnostics;
        var aiDevice = workspaceController.AiPreference.DeviceID;
        var snapGeom = snapSettings.Geometry;
        var knownSourceSize = EffectiveInspectionSourceSize();

        previewController.ScheduleReferenceRenderAsync(
            generation,
            appPaths,
            modelDir,
            aiDiag,
            gpuMode,
            aiDevice,
            engine => engine.Render(
                file,
                snapSettings,
                snapLut,
                targetEdge,
                interactive: false,
                output: null,
                statistics: true,
                clipping: false,
                viewportPreview: true)).ContinueWith(task => Dispatcher.BeginInvoke(() =>
        {
            if (task.IsCanceled ||
                documentController.Closing ||
                previewController.ReferenceRenderGeneration != generation ||
                documentController.OpenRevision != openRevision ||
                previewController.ReferenceSource != kind)
                return;

            previewController.ReferenceLoading = false;
            if (task.IsCompletedSuccessfully && task.Result is { } rendered)
            {
                previewController.ReferenceFrame = rendered;
                previewController.ReferenceGeometrySettings = snapGeom;
                if (knownSourceSize is { } srcSize)
                {
                    previewController.ReferenceSourceSize = srcSize;
                }
                else
                {
                    var outW = rendered.NativeWidth > 0 ? rendered.NativeWidth : rendered.PixelWidth;
                    var outH = rendered.NativeHeight > 0 ? rendered.NativeHeight : rendered.PixelHeight;
                    previewController.ReferenceSourceSize = GeometryCoordinateMapper.InferSourceSize(outW, outH, snapGeom);
                }
                previewController.ReferenceError = null;
            }
            else
            {
                var error = task.Exception?.GetBaseException();
                previewController.ReferenceError = error?.Message ?? Loc.Text("无法加载参考图像");
            }
            RefreshReferenceViewUi();
        }), TaskScheduler.Default);
    }

    private void PinReferencePhoto(string path, ReferenceSourceKind kind, bool readSavedEdits, int? edge)
    {
        if (documentController.File == null || canvasController.Transform.Active || string.IsNullOrWhiteSpace(path))
            return;

        CancelViewingInput();
        var generation = previewController.AdvanceReferenceGeneration();
        previewController.View.SelectReference(kind);
        previewController.ReferenceFrame = null;
        previewController.ReferenceLoading = true;
        previewController.ReferenceError = null;
        previewController.ReferenceGeometrySettings = null;
        previewController.ReferenceSourceSize = null;
        RefreshReferenceViewUi();

        var openRevision = documentController.OpenRevision;
        var targetEdge = edge ?? Math.Max(800, previewController.PreviewLongEdge);
        var gpuMode = RequestedGpuMode;
        var appPaths = documentController.Paths;
        var modelDir = ResolveAIModelDirectory();
        var aiDiag = workspaceController.AiDiagnostics;
        var aiDevice = workspaceController.AiPreference.DeviceID;
        var store = readSavedEdits ? documentController.EditStore : null;
        var lookLibrary = inspectorController.LookLibrary;

        previewController.ScheduleReferenceRenderAsync(
            generation,
            appPaths,
            modelDir,
            aiDiag,
            gpuMode,
            aiDevice,
            engine =>
            {
                // Strictly read-only: NEVER call SaveState, Save, ResetToUnmodified,
                // RepairLegacyNormalX3fOnOpen, or CommitProcessingMigration for any reference image.
                SavedEdit? savedEdit = null;
                if (store != null)
                {
                    try { savedEdit = store.ReadState(path).Edit; }
                    catch { savedEdit = null; }
                }
                var refSettings = savedEdit != null
                    ? savedEdit.Settings.Restore()
                    : PhotoInput.PrepareDefaultSettings(path);
                refSettings.AIDenoiseEnabled = false;
                refSettings.HDRCameraAIEnabled = false;
                var lut = savedEdit != null && !refSettings.IsHDREditing
                    ? documentController.ResolveLook(savedEdit, lookLibrary)
                    : null;
                return engine.Render(
                    path,
                    refSettings,
                    lut,
                    targetEdge,
                    interactive: false,
                    output: null,
                    statistics: true,
                    clipping: false,
                    viewportPreview: true);
            }).ContinueWith(task => Dispatcher.BeginInvoke(() =>
        {
            if (task.IsCanceled ||
                documentController.Closing ||
                previewController.ReferenceRenderGeneration != generation ||
                documentController.OpenRevision != openRevision ||
                previewController.ReferenceSource != kind)
                return;

            previewController.ReferenceLoading = false;
            if (task.IsCompletedSuccessfully && task.Result is { } rendered)
            {
                previewController.ReferenceFrame = rendered;
                previewController.ReferenceError = null;
            }
            else
            {
                var error = task.Exception?.GetBaseException();
                previewController.ReferenceError = error?.Message ?? Loc.Text("无法加载参考图像");
            }
            RefreshReferenceViewUi();
        }), TaskScheduler.Default);
    }

    internal void ClearReferenceView(bool evictCache = true)
    {
        var wasActive = previewController.IsReferenceViewActive ||
                        previewController.ReferenceSource != null ||
                        previewController.ReferenceFrame != null;
        canvasController.ClearReferenceInspectionHover();
        previewController.ClearReferenceView(evictCache);
        if (wasActive && !documentController.Closing)
            RefreshReferenceViewUi();
        else if (ReferenceHistogram != null)
        {
            ReferenceHistogram.Bins = null;
            ReferenceHistogram.SetHdrStatistics(null, 1);
            ReferenceHistogram.SetLuminanceCursor(null);
            ReferenceHistogram.InvalidateVisual();
        }
    }

    internal void ReclaimPreviewCaches()
    {
        ClearReferenceView(evictCache: true);
        canvasController.ClearFocusPointCache();
        ClearScopesCache();
        AnalogBridge.TrimMemory();
        if (!documentController.Closing)
            RefreshInspection();
    }

    internal void OpenExternalReferenceDialog()
    {
        if (documentController.File == null || canvasController.Transform.Active || documentController.Exporting)
            return;
        var picker = new OpenFileDialog
        {
            Title = Loc.Text("选择外部参考图像"),
            Filter = Loc.Text("照片|") + LibraryEntry.ImageFilter,
            Multiselect = false
        };
        if (picker.ShowDialog(this) == true)
            PinExternalReferenceImage(picker.FileName);
    }

    private void RefreshReferenceViewUi()
    {
        if (!IsLoaded) return;
        RefreshComparisonLayout();
        RefreshComparisonSelection();
        RefreshViewingFrames();
        RefreshHistogramWorkspace();
    }

    private void ShowSnapshotsClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.File == null || documentController.Closing) return;
        CancelViewingInput();
        snapshotActionError = null;
        ReloadEditSnapshots();
        var dialog = new SnapshotDialog(
            this,
            () => editSnapshots,
            () => quarantinedSnapshots,
            () => snapshotLoadError,
            () => snapshotActionError,
            () => CurrentSnapshotRendition,
            () => CanCreateEditSnapshot,
            () => CanApplyEditSnapshot,
            () => !canvasController.Transform.Active && previewController.Result != null,
            ReloadEditSnapshots,
            CreateEditSnapshot,
            RenameEditSnapshot,
            DeleteEditSnapshot,
            DeleteQuarantinedEditSnapshot,
            ApplyEditSnapshot,
            entry => PinSnapshotReference(entry));
        dialog.ShowDialog();
    }

    private void CompareBeforeAfterClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.File == null || canvasController.Transform.Active || documentController.Exporting)
            return;
        ClearReferenceView(evictCache: true);
        SetComparisonMode(true, previewController.View.PreferredMode == ComparisonMode.Wipe);
    }

    private void CompareFolderPhotoSubmenuOpened(object sender, RoutedEventArgs e)
    {
        if (sender is not MenuItem menu) return;
        menu.Items.Clear();
        var candidates = ActiveFolderReferenceCandidates();
        if (candidates.Count == 0)
        {
            menu.Items.Add(new MenuItem
            {
                Header = Loc.Text("当前文件夹没有其他照片"),
                IsEnabled = false
            });
            return;
        }
        var currentRefPath = previewController.ReferenceSource is { Kind: ReferenceSourceKindType.FolderPhoto, Path: { } p } ? p : null;
        foreach (var path in candidates)
        {
            var item = new MenuItem
            {
                Header = Path.GetFileName(path),
                IsCheckable = true,
                IsChecked = currentRefPath != null && StringComparer.OrdinalIgnoreCase.Equals(currentRefPath, path)
            };
            item.Click += (_, _) => PinFolderReferencePhoto(path);
            menu.Items.Add(item);
        }
    }

    private void OpenExternalReferenceClicked(object sender, RoutedEventArgs e) =>
        OpenExternalReferenceDialog();

    private void ExitReferenceViewClicked(object sender, RoutedEventArgs e)
    {
        ClearReferenceView(evictCache: true);
        SetComparisonMode(false, false);
    }

    private static string FormatSnapshotError(Exception error)
    {
        if (error is EditSnapshotException)
            return error.Message;
        if (error is AdjustmentTransferException or PhotoChangedException or AdjustmentOperationExpiredException or AdjustmentHistoryOrderException)
            return AdjustmentTransferPresentation.Error(error);
        if (error is HDRModeException)
            return error.Message;
        return string.IsNullOrWhiteSpace(error.Message) ? Loc.Text("快照操作失败，请重试。") : error.Message;
    }
}
