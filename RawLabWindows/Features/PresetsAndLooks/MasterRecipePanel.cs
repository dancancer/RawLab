using System.IO;
using System.Windows;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

public partial class MainWindow
{
    private sealed record MasterRecipePreviewRenderTarget(
        MasterRecipePreviewKey Key,
        string Path,
        int GpuMode,
        AppPaths AppPaths,
        AIDiagnosticStore AiDiagnostics,
        string? AiModelDirectory,
        string AiDeviceId);

    private sealed class EmptyMasterRecipeBatchSession : IMasterRecipePreviewBatchSession<BitmapSource>
    {
        internal static readonly EmptyMasterRecipeBatchSession Instance = new();
        public BitmapSource? Render(MasterRecipe recipe, Adjustments previewSettings, CancellationToken cancellationToken) => null;
        public void Dispose() { }
    }

    private sealed class MasterRecipePreviewEnginePool : IDisposable
    {
        private readonly object gate = new();
        private RenderEngine? cachedEngine;
        private (int GpuMode, string? AiModelDirectory, string AiDeviceId)? cachedConfig;
        private bool leased;
        private bool releaseOnReturn;
        private bool disposed;
        private ulong epoch;

        public RenderEngine Acquire(MasterRecipePreviewRenderTarget target)
        {
            RenderEngine? stale = null;
            ulong acquireEpoch;
            var config = (target.GpuMode, target.AiModelDirectory, target.AiDeviceId);
            lock (gate)
            {
                acquireEpoch = epoch;
                if (!disposed && !leased && cachedEngine != null)
                {
                    if (cachedConfig == config)
                    {
                        leased = true;
                        return cachedEngine;
                    }
                    stale = cachedEngine;
                    cachedEngine = null;
                    cachedConfig = null;
                }
            }
            stale?.Dispose();
            var created = new RenderEngine(
                gpuMode: target.GpuMode,
                aiModelDirectory: target.AiModelDirectory,
                aiDeviceID: target.AiDeviceId,
                aiDiagnostics: target.AiDiagnostics,
                appPaths: target.AppPaths);
            lock (gate)
            {
                if (!disposed && !leased && cachedEngine == null && epoch == acquireEpoch)
                {
                    cachedEngine = created;
                    cachedConfig = config;
                    leased = true;
                }
            }
            return created;
        }

        public void Return(RenderEngine engine)
        {
            RenderEngine? toDispose = null;
            lock (gate)
            {
                if (ReferenceEquals(cachedEngine, engine))
                {
                    leased = false;
                    if (disposed || releaseOnReturn)
                    {
                        toDispose = cachedEngine;
                        cachedEngine = null;
                        cachedConfig = null;
                        releaseOnReturn = false;
                    }
                }
                else
                {
                    toDispose = engine;
                }
            }
            toDispose?.Dispose();
        }

        public void ReleaseCached()
        {
            RenderEngine? toDispose = null;
            lock (gate)
            {
                epoch++;
                if (leased)
                {
                    releaseOnReturn = true;
                }
                else if (cachedEngine != null)
                {
                    toDispose = cachedEngine;
                    cachedEngine = null;
                    cachedConfig = null;
                }
            }
            toDispose?.Dispose();
        }

        public void Dispose()
        {
            RenderEngine? toDispose = null;
            lock (gate)
            {
                disposed = true;
                epoch++;
                if (leased)
                {
                    releaseOnReturn = true;
                }
                else if (cachedEngine != null)
                {
                    toDispose = cachedEngine;
                    cachedEngine = null;
                    cachedConfig = null;
                }
            }
            toDispose?.Dispose();
        }
    }

    private sealed class RenderEngineMasterRecipeBatchSession(
        MasterRecipePreviewRenderTarget target,
        MasterRecipePreviewEnginePool enginePool)
        : IMasterRecipePreviewBatchSession<BitmapSource>
    {
        private readonly RenderEngine engine = enginePool.Acquire(target);
        private bool disposed;

        public BitmapSource? Render(MasterRecipe recipe, Adjustments previewSettings, CancellationToken cancellationToken)
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (!File.Exists(target.Path) || (!string.IsNullOrEmpty(recipe.LutPath) && !File.Exists(recipe.LutPath)))
                return null;

            var thread = Thread.CurrentThread;
            var originalPriority = thread.Priority;
            engine.SetCancellation(cancellationToken);
            try
            {
                thread.Priority = ThreadPriority.BelowNormal;
                var rendered = engine.Render(
                    target.Path,
                    previewSettings,
                    recipe.LutPath,
                    MasterRecipePreviewPlanner.ThumbnailLongEdge,
                    interactive: true,
                    statistics: false,
                    clipping: false,
                    viewportPreview: true);
                if (rendered == null) return null;
                try
                {
                    var bitmap = rendered.Image;
                    if (!bitmap.IsFrozen && bitmap.CanFreeze)
                        bitmap.Freeze();
                    return bitmap;
                }
                finally
                {
                    engine.ReleaseDisplayResourceIfUnreferenced(rendered.DisplayResource);
                }
            }
            finally
            {
                thread.Priority = originalPriority;
                try { engine.SetCancellation(CancellationToken.None); }
                catch { }
            }
        }

        public void Dispose()
        {
            if (disposed) return;
            disposed = true;
            enginePool.Return(engine);
        }
    }

    private readonly MasterRecipePreviewEnginePool masterRecipePreviewEnginePool = new();
    private MasterRecipePreviewCoordinator<BitmapSource>? masterRecipePreviews;
    private MasterRecipePreviewRenderTarget? activeMasterRecipeRenderTarget;
    private bool wasMasterRecipePanelVisible;

    private string LookTitle => inspectorController.LookTitle(documentController.Settings, documentController.Lut);

    private bool IsMasterRecipePanelVisible =>
        ShowsInspector &&
        !documentController.Closing &&
        !documentController.Settings.IsHDREditing &&
        !inspectorController.QuickPresetsVisible &&
        !inspectorController.IsLocalCategoryActive &&
        !canvasController.Transform.Active &&
        MasterRecipePanel.Visibility == Visibility.Visible &&
        (inspectorController.IsMultiExpandActive
            ? inspectorController.IsToolExpanded(EditorAdjustmentTool.MasterRecipe)
            : inspectorController.ExpandedGroup == EditorAdjustmentGroup.Looks &&
              inspectorController.ToolMode == EditorToolMode.MasterRecipe);

    private bool ShouldYieldMasterRecipePreviews =>
        previewController.Scheduler.Busy ||
        previewResize.IsEnabled ||
        documentController.Interacting ||
        documentController.Exporting ||
        workspaceController.AiJob.State.IsRunning ||
        documentController.ProcessingMigrationBusy ||
        previewController.HdrModeSwitching ||
        previewController.CameraHDRPreflight;

    private MasterRecipePreviewCoordinator<BitmapSource> EnsureMasterRecipePreviews() =>
        masterRecipePreviews ??= new MasterRecipePreviewCoordinator<BitmapSource>(
            createSession: CreateMasterRecipeBatchSession,
            onPreviewReady: (recipeId, image) =>
            {
                if (!documentController.Closing)
                    toolPaletteBuilder.SetMasterRecipePreview(recipeId, image);
            },
            onResetPreviews: () =>
            {
                if (!documentController.Closing)
                    toolPaletteBuilder.ResetMasterRecipePreviews();
            },
            dispatchUi: action =>
            {
                if (Dispatcher.HasShutdownStarted || Dispatcher.HasShutdownFinished) return;
                if (Dispatcher.CheckAccess()) action();
                else _ = Dispatcher.BeginInvoke(action);
            },
            isUnderMemoryPressure: EditedPhotoPreviews.IsSystemMemoryUnderPressure,
            onEvictResources: masterRecipePreviewEnginePool.ReleaseCached);

    private IMasterRecipePreviewBatchSession<BitmapSource> CreateMasterRecipeBatchSession(MasterRecipePreviewKey key)
    {
        var target = Volatile.Read(ref activeMasterRecipeRenderTarget);
        if (target == null || target.Key != key)
            return EmptyMasterRecipeBatchSession.Instance;
        return new RenderEngineMasterRecipeBatchSession(target, masterRecipePreviewEnginePool);
    }

    private string? CurrentMasterRecipePreviewSourceId()
    {
        var file = documentController.File;
        if (string.IsNullOrEmpty(file)) return null;
        var identity = CurrentViewSource;
        return identity != null
            ? $"{identity.Path}|{identity.Length}|{identity.Modified}|{identity.Created}|{identity.FileID ?? ""}"
            : $"{file}|{documentController.OpenRevision}";
    }

    internal void SyncMasterRecipePreviews()
    {
        if (!documentController.Ready || documentController.Closing) return;

        var file = documentController.File;
        var settings = documentController.Settings;
        var sourceId = CurrentMasterRecipePreviewSourceId();
        var isRaw = file != null && PhotoInput.IsRaw(file);
        var key = MasterRecipePreviewPlanner.MakeKey(sourceId, settings, isRaw);

        if (key == null || file == null)
        {
            Volatile.Write(ref activeMasterRecipeRenderTarget, null);
            masterRecipePreviews?.Sync(null, null, panelVisible: false, yieldForPriorityWork: true);
            return;
        }

        var coordinator = EnsureMasterRecipePreviews();
        var panelVisible = IsMasterRecipePanelVisible;
        var panelJustOpened = panelVisible && !wasMasterRecipePanelVisible;
        wasMasterRecipePanelVisible = panelVisible;
        var yieldForPriority = ShouldYieldMasterRecipePreviews;
        if (panelVisible && !yieldForPriority)
        {
            var target = new MasterRecipePreviewRenderTarget(
                key,
                file,
                RequestedGpuMode == 0 ? 0 : 1,
                documentController.Paths,
                workspaceController.AiDiagnostics,
                ResolveAIModelDirectory(),
                workspaceController.AiPreference.DeviceID);
            Volatile.Write(ref activeMasterRecipeRenderTarget, target);
        }

        coordinator.Sync(key, settings, panelVisible, yieldForPriority, immediate: panelJustOpened);
    }

    internal void ClearMasterRecipePreviews()
    {
        wasMasterRecipePanelVisible = false;
        Volatile.Write(ref activeMasterRecipeRenderTarget, null);
        if (masterRecipePreviews != null)
            masterRecipePreviews.Clear();
        else
            toolPaletteBuilder.ResetMasterRecipePreviews();
        masterRecipePreviewEnginePool.ReleaseCached();
    }

    private void DisposeMasterRecipePreviews()
    {
        wasMasterRecipePanelVisible = false;
        Volatile.Write(ref activeMasterRecipeRenderTarget, null);
        masterRecipePreviews?.Dispose();
        masterRecipePreviewEnginePool.Dispose();
    }

    private void RefreshMasterRecipePanel(Adjustments settings, string? file, bool effectiveBlocked, bool recipeSelected)
    {
        MasterRecipePanel.Visibility = recipeSelected ? Visibility.Visible : Visibility.Collapsed;
        MasterRecipeCategory.Tag = recipeSelected ? "selected" : null;
        MasterRecipeCategoryRing.Selected = recipeSelected;
        MasterRecipeCategoryRing.Progress = settings.MasterRecipeID == null ? 0 : 1;
        MasterRecipeCategoryRing.InvalidateVisual();
        var isRaw = file == null || PhotoInput.IsRaw(file);
        ApplyRecipeFromOriginalButton.IsEnabled = file != null && !effectiveBlocked && !canvasController.Transform.Active &&
            settings.CanApplyMasterRecipeFromOriginal(isRaw);
        foreach (var pair in toolPaletteBuilder.RecipeButtons)
        {
            var selected = pair.Key == (settings.MasterRecipeID ?? "");
            pair.Value.Tag = selected ? "selected" : null;
            System.Windows.Automation.AutomationProperties.SetItemStatus(pair.Value, selected ? Loc.Text("已应用") : "");
        }
    }

    private void ApplyRecipeFromOriginalClicked(object sender, RoutedEventArgs e) =>
        _ = ApplyMasterRecipeFromOriginal();

    internal bool ApplyMasterRecipeFromOriginal()
    {
        if (documentController.File == null || documentController.Exporting || documentController.Closing ||
            inspectorController.PendingAllReset != null || documentController.Settings.IsHDREditing ||
            !ResolveTransformDraft())
            return false;
        var isRaw = PhotoInput.IsRaw(documentController.File);
        if (!documentController.Settings.ApplyCurrentMasterRecipeFromOriginal(isRaw))
            return false;
        CancelParameterInputs();
        CancelEditGesture();
        documentController.Lut = documentController.Settings.Recipe?.LutPathForVersion(documentController.Settings.MasterRecipeSettingsVersion);
        MarkEdited();
        RefreshControls();
        Schedule();
        return true;
    }

    private void BuildMasterRecipes()
    {
        toolPaletteBuilder.BuildMasterRecipes(
            RecipeStrip,
            FindResource,
            recipe =>
            {
                if (documentController.Exporting || !ResolveTransformDraft() ||
                    (recipe == null && documentController.Settings.MasterRecipeID == null)) return;
                var isRaw = documentController.File == null || PhotoInput.IsRaw(documentController.File);
                if (recipe != null)
                {
                    documentController.Settings.ApplyMasterRecipe(recipe, isRaw);
                    documentController.Lut = recipe.LutPathForVersion(recipe.SettingsVersion);
                }
                else
                {
                    try { documentController.Settings.ClearMasterRecipe(isRaw); }
                    catch (Exception error) { Report(error); return; }
                    documentController.Lut = null;
                }
                MarkEdited();
                RefreshControls();
                Schedule();
            });
        masterRecipePreviews?.ReapplyCachedPreviews();
    }

    private void MasterRecipeCategoryClicked(object sender, RoutedEventArgs e) =>
        SelectTool(EditorAdjustmentTool.MasterRecipe);
}
