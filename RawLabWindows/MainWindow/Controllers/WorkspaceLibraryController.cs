using System.IO;
using System.Text.Json;
using System.Windows;

namespace RawLab.Windows;

internal sealed record WorkspaceWidths(double Library, double Inspector);

internal sealed class WorkspaceLibraryController : IDisposable
{
    internal const int MaxAIReprepareAttempts = 3;

    private readonly Library library;
    private readonly WorkspaceLayout workspaceLayout = new();
    private readonly WorkspacePhotoSelection workspaceSelection = new();
    private readonly BatchSelectionSession collection = new();
    private readonly HashSet<LibraryEntry> visibleThumbnails = [];
    private readonly HashSet<LibraryEntry> activeThumbnails = [];
    private long thumbnailRefreshGeneration;

    private string workspaceWidthsPath;
    private (EditorAdjustmentTool Tool, bool Perspective)? suspendedTransform;
    private bool histogramExpanded = true;

    private LibraryEntry? contextEntry;
    private LibraryEntry? browsedFolder;
    private EditedPhotoPreviews? photoPreviews;
    private string? photoPreviewCacheDirectory;
    private string? acceptedPhotoPreviewResources;
    private FileSystemWatcher? photoFolderWatch;
    private long browseRevision;
    private bool readingFolder;
    private Exception? folderError;
    private bool revealingFolder;
    private IReadOnlyList<string> folderPhotoOrder = [];

    private BatchSelectionWindow? collectionWindow;

    private readonly AIDenoiseJob aiJob;
    private AIModelPackageManager aiModelManager;
    private AIGpuPreferenceStore aiPreferenceStore;
    private InspectorPreferenceStore inspectorPreferenceStore;
    private ScopesPreferenceStore scopesPreferenceStore;
    private AIDiagnosticStore aiDiagnostics;
    private AIGpuPreference aiPreference;
    private bool aiManuallyRequested;
    private AIDenoiseIdentity? aiNotReadyIdentity;
    private int aiNotReadyAttempts;

    private readonly DesktopUpdateController desktopUpdates;
    private SoftwareUpdateWindow? softwareUpdateWindow;
    private AboutWindow? aboutWindow;
    private bool preservingUpdateNavigation, updateQuitPending, updateQuitApproved;

    internal WorkspaceLibraryController(
        AppPaths appPaths,
        Library? library,
        AIDenoiseJob aiJob,
        AIModelPackageManager aiModelManager,
        AIGpuPreferenceStore aiPreferenceStore,
        AIDiagnosticStore aiDiagnostics,
        AIGpuPreference aiPreference,
        DesktopUpdateController desktopUpdates,
        InspectorPreferenceStore? inspectorPreferenceStore = null,
        ScopesPreferenceStore? scopesPreferenceStore = null)
    {
        this.library = library ?? new Library(appPaths.FoldersPath);
        this.workspaceWidthsPath = appPaths.WorkspaceWidthsPath;
        this.photoPreviewCacheDirectory = appPaths.EditedPhotoPreviewCacheDirectory;
        this.aiJob = aiJob ?? throw new ArgumentNullException(nameof(aiJob));
        this.aiModelManager = aiModelManager ?? throw new ArgumentNullException(nameof(aiModelManager));
        this.aiPreferenceStore = aiPreferenceStore ?? throw new ArgumentNullException(nameof(aiPreferenceStore));
        this.inspectorPreferenceStore = inspectorPreferenceStore ?? new InspectorPreferenceStore(appPaths.InspectorPreferencesPath);
        this.scopesPreferenceStore = scopesPreferenceStore ?? new ScopesPreferenceStore(appPaths.ScopesPreferencesPath);
        this.aiDiagnostics = aiDiagnostics ?? throw new ArgumentNullException(nameof(aiDiagnostics));
        this.aiPreference = aiPreference ?? new AIGpuPreference();
        this.desktopUpdates = desktopUpdates ?? throw new ArgumentNullException(nameof(desktopUpdates));
    }

    internal Library Library => library;
    internal WorkspaceLayout WorkspaceLayout => workspaceLayout;
    internal WorkspacePhotoSelection WorkspaceSelection => workspaceSelection;
    internal BatchSelectionSession Collection => collection;
    internal HashSet<LibraryEntry> VisibleThumbnails => visibleThumbnails;
    internal HashSet<LibraryEntry> ActiveThumbnails => activeThumbnails;
    internal long ThumbnailRefreshGeneration { get => thumbnailRefreshGeneration; set => thumbnailRefreshGeneration = value; }

    internal string WorkspaceWidthsPath { get => workspaceWidthsPath; set => workspaceWidthsPath = value; }
    internal (EditorAdjustmentTool Tool, bool Perspective)? SuspendedTransform { get => suspendedTransform; set => suspendedTransform = value; }
    internal bool HistogramExpanded { get => histogramExpanded; set => histogramExpanded = value; }

    internal LibraryEntry? ContextEntry { get => contextEntry; set => contextEntry = value; }
    internal LibraryEntry? BrowsedFolder { get => browsedFolder; set => browsedFolder = value; }
    internal EditedPhotoPreviews? PhotoPreviewsInstance { get => photoPreviews; set => photoPreviews = value; }
    internal string? PhotoPreviewCacheDirectory { get => photoPreviewCacheDirectory; set => photoPreviewCacheDirectory = value; }
    internal string? AcceptedPhotoPreviewResources { get => acceptedPhotoPreviewResources; set => acceptedPhotoPreviewResources = value; }
    internal FileSystemWatcher? PhotoFolderWatch { get => photoFolderWatch; set => photoFolderWatch = value; }
    internal long BrowseRevision { get => browseRevision; set => browseRevision = value; }
    internal bool ReadingFolder { get => readingFolder; set => readingFolder = value; }
    internal Exception? FolderError { get => folderError; set => folderError = value; }
    internal bool RevealingFolder { get => revealingFolder; set => revealingFolder = value; }
    internal IReadOnlyList<string> FolderPhotoOrder { get => folderPhotoOrder; set => folderPhotoOrder = value; }

    internal BatchSelectionWindow? CollectionWindow { get => collectionWindow; set => collectionWindow = value; }

    internal AIDenoiseJob AiJob => aiJob;
    internal AIModelPackageManager AiModelManager { get => aiModelManager; set => aiModelManager = value; }
    internal AIGpuPreferenceStore AiPreferenceStore { get => aiPreferenceStore; set => aiPreferenceStore = value; }
    internal InspectorPreferenceStore InspectorPreferenceStore { get => inspectorPreferenceStore; set => inspectorPreferenceStore = value; }
    internal ScopesPreferenceStore ScopesPreferenceStore { get => scopesPreferenceStore; set => scopesPreferenceStore = value; }
    internal AIDiagnosticStore AiDiagnostics { get => aiDiagnostics; set => aiDiagnostics = value; }
    internal AIGpuPreference AiPreference { get => aiPreference; set => aiPreference = value; }
    internal bool AiManuallyRequested { get => aiManuallyRequested; set => aiManuallyRequested = value; }
    internal AIDenoiseIdentity? AiNotReadyIdentity { get => aiNotReadyIdentity; set => aiNotReadyIdentity = value; }
    internal int AiNotReadyAttempts { get => aiNotReadyAttempts; set => aiNotReadyAttempts = value; }

    internal DesktopUpdateController DesktopUpdates => desktopUpdates;
    internal SoftwareUpdateWindow? SoftwareUpdateWindow { get => softwareUpdateWindow; set => softwareUpdateWindow = value; }
    internal AboutWindow? AboutWindow { get => aboutWindow; set => aboutWindow = value; }
    internal bool PreservingUpdateNavigation { get => preservingUpdateNavigation; set => preservingUpdateNavigation = value; }
    internal bool UpdateQuitPending { get => updateQuitPending; set => updateQuitPending = value; }
    internal bool UpdateQuitApproved { get => updateQuitApproved; set => updateQuitApproved = value; }
    internal bool UpdateInstallationActive => desktopUpdates.BlocksEditing;

    internal bool ShowsPhotoWorkspace => workspaceLayout.Mode != WorkspaceMode.Selection;
    internal bool ShowsInspector(string? file) => workspaceLayout.ShowsInspector(file != null);

    internal static int RequestedAIBackendForGpuIndex(int gpuModeSelectedIndex) => gpuModeSelectedIndex == 2 ? 3 : 2;
    internal static int RequestedGpuModeForGpuIndex(int gpuModeSelectedIndex) =>
        gpuModeSelectedIndex == 0 ? 1 : gpuModeSelectedIndex == 1 ? 0 : 2;

    internal string? ResolveAIModelDirectory(AppPaths appPaths) =>
        RenderEngine.ResolveAIModelDirectory(appPaths, aiModelManager?.Store);

    internal bool HasAIModel(AppPaths appPaths) =>
        aiModelManager.State.IsInstalled || ResolveAIModelDirectory(appPaths) != null;

    internal bool CanRemoveDownloadedAIModel(bool schedulerBusy, bool exporting, bool autoExposing, bool transferPreparing, bool closing) =>
        aiModelManager.State.IsDownloadedInstalled && !aiModelManager.State.IsBusy &&
        !aiJob.State.IsRunning && aiJob.Completion.IsCompleted && !schedulerBusy && !exporting &&
        !autoExposing && !transferPreparing && !(photoPreviews?.IsPreparingAI == true) && !closing;

    internal bool CanStartAI(
        string? file,
        Adjustments settings,
        HDRSourceInfo? hdrSource,
        AppPaths appPaths,
        int requestedGpuMode,
        bool exporting,
        bool transformActive,
        bool closing) =>
        file != null &&
        (settings.IsHDREditing
            ? PhotoInput.IsHDRCameraAICandidate(hdrSource) && settings.HDR!.CameraSettings.AllowsAI && requestedGpuMode != 2
            : !PhotoInput.IsNormalX3f(file, settings) && PhotoInput.IsRaw(file)) &&
        RenderEngine.AIAvailable && RenderEngine.AIHardwareAvailable &&
        HasAIModel(appPaths) && !aiModelManager.State.IsBusy &&
        RenderEngine.GetAIDevices().IsAvailable(aiPreference.DeviceID) &&
        !exporting && !transformActive && !closing;

    internal bool IsAIResultReady(
        string? file,
        Adjustments settings,
        LensSettings previewLens,
        OriginalIdentity? currentViewSource,
        int requestedAIBackend)
    {
        if (!settings.ActiveAIDenoise) return true;
        try
        {
            var workSettings = settings.Clone();
            workSettings.Lens = previewLens;
            return file != null && currentViewSource is { } source &&
                aiJob.State.Status == AIDenoiseStatus.Ready &&
                aiJob.Identity == AIDenoiseIdentity.Read(file, workSettings, requestedAIBackend, aiPreference.DeviceID, source);
        }
        catch (Exception error) when (PreviewFallback.IsFileIdentityFailure(error))
        {
            return false;
        }
    }

    internal bool IsAIBlocked(
        string? file,
        Adjustments settings,
        LensSettings previewLens,
        OriginalIdentity? currentViewSource,
        int requestedAIBackend) =>
        aiJob.State.IsRunning || !IsAIResultReady(file, settings, previewLens, currentViewSource, requestedAIBackend);

    internal void ResetAITask()
    {
        aiManuallyRequested = false;
        aiNotReadyIdentity = null;
        aiNotReadyAttempts = 0;
        aiJob.Reset();
    }

    internal bool HasPendingAIReset(EditorResetScope scope) =>
        EditorAdjustmentRules.ResetsAI(scope) && aiManuallyRequested;

    internal sealed record AiExecutionHost(
        Func<string?> GetFile,
        Func<string?> GetLut,
        Func<Adjustments> GetSettings,
        Func<Adjustments> GetAIWorkSettings,
        Func<long> GetOpenRevision,
        Func<long> GetEditRevision,
        Func<bool> IsClosing,
        Func<bool> IsExporting,
        Func<bool> CanStartAI,
        Func<int> GetRequestedAIBackend,
        Func<OriginalIdentity?> GetCurrentViewSource,
        Action<string, long, OriginalIdentity> ApplyProbeResult,
        Func<SavedEdit> CaptureCurrentEdit,
        Func<bool> IsTransformActive,
        Action<string, long, long, SavedEdit, string?> UpdateTransformSource,
        Action<bool> SetExactReady,
        Action<bool> SetPreviewDeferred,
        Action MarkEdited,
        Action RefreshControls,
        Action Schedule,
        Action ClearPendingAllReset,
        Action FinishClose,
        Action<Exception> Report);

    internal void ReconcileAI(AiExecutionHost host)
    {
        var settings = host.GetSettings();
        if (settings.IsHDREditing && !settings.HDR!.CameraSettings.AllowsAI && aiManuallyRequested) ResetAITask();
        if (!settings.ActiveAIDenoise && !aiManuallyRequested)
        {
            if (aiJob.State.Status is AIDenoiseStatus.Running or AIDenoiseStatus.Ready) aiJob.Reset();
            return;
        }
        var file = host.GetFile();
        if (file == null || host.IsClosing()) return;
        try
        {
            if (host.GetCurrentViewSource() is not { } source) return;
            var identity = AIDenoiseIdentity.Read(file, host.GetAIWorkSettings(), host.GetRequestedAIBackend(), aiPreference.DeviceID, source);
            if (identity != aiJob.Identity) RequestAI(false, host);
        }
        catch (Exception error) when (PreviewFallback.IsFileIdentityFailure(error)) { host.Report(error); }
    }

    internal async void RequestAI(bool explicitRequest, AiExecutionHost host)
    {
        var path = host.GetFile();
        if (path == null || host.IsClosing() || host.IsExporting()) return;
        if (explicitRequest && !host.CanStartAI()) return;
        try
        {
            var revision = host.GetOpenRevision();
            var source = host.GetCurrentViewSource();
            if (source == null)
            {
                if (!explicitRequest) return;
                source = await Task.Run(() => OriginalIdentity.Read(path));
                if (host.IsClosing() || host.GetFile() != path || host.GetOpenRevision() != revision) return;
                host.ApplyProbeResult(path, revision, source);
            }
            var snapshot = host.GetAIWorkSettings();
            var identity = AIDenoiseIdentity.Read(path, snapshot, host.GetRequestedAIBackend(), aiPreference.DeviceID, source);
            if (!explicitRequest && identity == aiJob.Identity) return;
            if (explicitRequest) aiManuallyRequested = true;
            if (explicitRequest || aiNotReadyIdentity != identity)
            {
                aiNotReadyIdentity = identity;
                aiNotReadyAttempts = 0;
            }
            host.SetExactReady(false);
            var work = aiJob.StartAsync(identity, snapshot);
            host.RefreshControls();
            var completed = await work;
            if (host.IsClosing()) return;
            if (!completed && revision == host.GetOpenRevision() && host.GetFile() == identity.Source.Path &&
                aiJob.Identity == identity &&
                aiJob.State.Status is AIDenoiseStatus.Failed or AIDenoiseStatus.Cancelled)
            {
                host.ClearPendingAllReset();
                aiManuallyRequested = false;
                if (!host.GetSettings().ActiveAIDenoise) host.Schedule();
                return;
            }
            var latestSource = host.GetCurrentViewSource();
            if (!completed || revision != host.GetOpenRevision() || host.GetFile() != identity.Source.Path ||
                aiJob.Identity != identity || aiJob.State.Status != AIDenoiseStatus.Ready ||
                latestSource == null ||
                AIDenoiseIdentity.Read(path, host.GetAIWorkSettings(), host.GetRequestedAIBackend(), aiPreference.DeviceID, latestSource) != identity)
                return;
            aiManuallyRequested = false;
            var settings = host.GetSettings();
            if (!settings.ActiveAIDenoise)
            {
                settings.ActiveAIDenoise = true;
                host.MarkEdited();
                // 首次开启只更新已提交的 AI 标志，草稿镜头仍等待 Apply。
                if (host.IsTransformActive())
                    host.UpdateTransformSource(path, host.GetOpenRevision(), host.GetEditRevision(), host.CaptureCurrentEdit(), host.GetLut());
            }
            host.RefreshControls();
            host.Schedule();
        }
        catch (Exception error) { if (!host.IsClosing()) host.Report(error); }
        finally
        {
            if (host.IsClosing()) host.FinishClose();
            else host.RefreshControls();
        }
    }

    internal void AIResultUnavailable(AiExecutionHost host)
    {
        if (!host.GetSettings().ActiveAIDenoise || aiJob.State.Status != AIDenoiseStatus.Ready ||
            aiJob.Identity is not { } identity) return;
        if (aiNotReadyIdentity != identity)
        {
            aiNotReadyIdentity = identity;
            aiNotReadyAttempts = 0;
        }
        if (++aiNotReadyAttempts > MaxAIReprepareAttempts)
        {
            aiJob.Fail(Loc.Text("AI 降噪结果连续未就绪，请重试。"));
            aiManuallyRequested = false;
            host.ClearPendingAllReset();
            host.RefreshControls();
            return;
        }
        aiJob.Reset();
        host.SetPreviewDeferred(true);
        if (!host.IsExporting()) ReconcileAI(host);
    }

    internal bool HandleAIFailure(Exception error, AiExecutionHost host)
    {
        if (!host.GetSettings().ActiveAIDenoise) return false;
        if (error is AINotReadyException) { AIResultUnavailable(host); return true; }
        if (error is AIDenoiseException)
        {
            host.ClearPendingAllReset();
            aiJob.Fail(error.Message, AIDiagnosticStore.ReportPath(error), AIDiagnosticStore.SaveFailed(error));
            host.RefreshControls();
            return true;
        }
        return false;
    }

    internal void LoadWorkspaceWidths()
    {
        try
        {
            var widths = AtomicJson.Read<WorkspaceWidths>(workspaceWidthsPath);
            if (double.IsFinite(widths.Library)) workspaceLayout.ResizeLibrary(widths.Library);
            if (double.IsFinite(widths.Inspector)) workspaceLayout.ResizeInspector(widths.Inspector);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException) { }
    }

    internal void SaveWorkspaceWidth(double workspaceWidth, bool libraryPane, double columnWidth)
    {
        if (WorkspaceLayout.Compact(workspaceWidth)) return;
        if (libraryPane) workspaceLayout.ResizeLibrary(columnWidth);
        else workspaceLayout.ResizeInspector(columnWidth);
        try { AtomicJson.Write(workspaceWidthsPath, new WorkspaceWidths(workspaceLayout.LibraryWidth, workspaceLayout.InspectorWidth)); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
    }

    internal void ForgetSelectionRange()
    {
        workspaceSelection.ForgetRange();
        folderPhotoOrder = [];
    }

    internal void SyncFolderPhotoOrder()
    {
        if (browsedFolder is not { } folder) return;
        folderPhotoOrder = folder.Photos.Select(photo => photo.Path).ToArray();
    }

    internal void RefreshPhotoMarks(string? currentFile)
    {
        if (browsedFolder is { } folder)
        {
            foreach (var photo in folder.Photos)
            {
                photo.IsSelected = StringComparer.OrdinalIgnoreCase.Equals(photo.Path, currentFile);
                photo.IsMarked = workspaceSelection.Marks.Contains(photo.Path);
            }
        }
    }

    internal void ObservePhotoFolder(
        LibraryEntry? folder,
        Func<bool> isClosing,
        Action<Action> dispatchUi,
        Action onFolderChanged,
        Action stopFolderRefresh)
    {
        if (folder?.Path == photoFolderWatch?.Path) return;
        photoFolderWatch?.Dispose();
        photoFolderWatch = null;
        stopFolderRefresh();
        if (folder == null) return;
        try
        {
            var watcher = new FileSystemWatcher(folder.Path)
            {
                NotifyFilter = NotifyFilters.FileName | NotifyFilters.LastWrite |
                    NotifyFilters.Size | NotifyFilters.CreationTime
            };
            FileSystemEventHandler changed = (_, _) => dispatchUi(() =>
            {
                if (!isClosing() && browsedFolder?.Path == watcher.Path) onFolderChanged();
            });
            watcher.Changed += changed;
            watcher.Created += changed;
            watcher.Deleted += changed;
            watcher.Renamed += (_, e) => changed(watcher, e);
            watcher.EnableRaisingEvents = true;
            photoFolderWatch = watcher;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or ArgumentException) { }
    }

    internal bool CollectionBusy(bool closing, bool exporting, bool transferPreparing) =>
        closing || exporting || transferPreparing || UpdateInstallationActive;

    internal string? CollectionSourceID(string? file, OriginalIdentity? cachedViewSource)
    {
        if (file == null) return null;
        if (cachedViewSource is { } cached) return cached.StableKey;
        try { return OriginalIdentity.Read(file).StableKey; }
        catch { return null; }
    }

    internal DragDropEffects HandleLibraryDragOver(IDataObject data, DragDropEffects allowedEffects, bool exporting, bool closing)
    {
        if (exporting || closing) return DragDropEffects.None;
        return data.GetDataPresent(DataFormats.FileDrop, false) ? allowedEffects & DragDropEffects.Copy : DragDropEffects.None;
    }

    internal DragDropEffects HandleLibraryDrop(
        IDataObject data,
        DragDropEffects allowedEffects,
        bool exporting,
        bool closing,
        Action<string> openFile,
        Action<Exception> report)
    {
        if (UpdateInstallationActive || exporting || closing || (allowedEffects & DragDropEffects.Copy) == 0 ||
            data.GetData(DataFormats.FileDrop) is not string[] paths)
            return DragDropEffects.None;
        var folders = paths.Where(Directory.Exists).ToArray();
        if (folders.Length > 0)
        {
            try
            {
                foreach (var folder in folders) library.Add(folder);
                return DragDropEffects.Copy;
            }
            catch (Exception error)
            {
                report(error);
                return DragDropEffects.None;
            }
        }
        if (paths.FirstOrDefault(path => File.Exists(path) && LibraryEntry.IsImage(path)) is { } raw)
        {
            openFile(raw);
            return DragDropEffects.Copy;
        }
        return DragDropEffects.None;
    }

    internal DragDropEffects HandleFilesDrop(
        IDataObject data,
        DragDropEffects allowedEffects,
        bool exporting,
        bool closing,
        Action<string> openFile,
        Action<Exception> report)
    {
        if (UpdateInstallationActive || exporting || closing || (allowedEffects & DragDropEffects.Copy) == 0 ||
            data.GetData(DataFormats.FileDrop) is not string[] paths)
            return DragDropEffects.None;
        var effects = DragDropEffects.None;
        var folders = paths.Where(Directory.Exists).ToArray();
        try
        {
            foreach (var path in folders) library.Add(path);
            if (folders.Length > 0) effects = DragDropEffects.Copy;
        }
        catch (Exception ex)
        {
            report(ex);
        }
        if (paths.FirstOrDefault(path => File.Exists(path) && LibraryEntry.IsImage(path)) is { } raw)
        {
            openFile(raw);
            effects = DragDropEffects.Copy;
        }
        return effects;
    }

    internal bool UpdateDataHealthy(AdjustmentPresetStore presetStore, EditStore? editStore, LookLibrary? lookLibrary, bool updateJournalLoadFailed)
    {
        try
        {
            _ = presetStore.List();
            return editStore != null && lookLibrary != null && !updateJournalLoadFailed;
        }
        catch
        {
            return false;
        }
    }

    public void Dispose()
    {
        photoFolderWatch?.Dispose();
        photoFolderWatch = null;
        aiModelManager.CancelDownload();
    }
}
