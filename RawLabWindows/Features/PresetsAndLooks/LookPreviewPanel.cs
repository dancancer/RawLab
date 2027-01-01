using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace RawLab.Windows;

public partial class MainWindow
{
    private sealed record LookPreviewRenderTarget(
        string SourceId,
        string Path,
        int GpuMode,
        AppPaths AppPaths,
        AIDiagnosticStore AiDiagnostics,
        string? AiModelDirectory,
        string AiDeviceId);

    private sealed class EmptyLookPreviewBatchSession : ILookPreviewBatchSession<BitmapSource>
    {
        internal static readonly EmptyLookPreviewBatchSession Instance = new();
        public BitmapSource? Render(LookPreviewRenderRequest request, CancellationToken cancellationToken) => null;
        public void Dispose() { }
    }

    private sealed class LookPreviewEnginePool : IDisposable
    {
        private readonly object gate = new();
        private RenderEngine? cachedEngine;
        private (int GpuMode, string? AiModelDirectory, string AiDeviceId)? cachedConfig;
        private bool leased;
        private bool releaseOnReturn;
        private bool disposed;
        private ulong epoch;

        public RenderEngine Acquire(LookPreviewRenderTarget target)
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

    private sealed class RenderEngineLookPreviewBatchSession(
        LookPreviewRenderTarget target,
        LookPreviewEnginePool enginePool)
        : ILookPreviewBatchSession<BitmapSource>
    {
        private readonly RenderEngine engine = enginePool.Acquire(target);
        private bool disposed;

        public BitmapSource? Render(LookPreviewRenderRequest request, CancellationToken cancellationToken)
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (!File.Exists(target.Path) || (!string.IsNullOrEmpty(request.LutPath) && !File.Exists(request.LutPath)))
                return null;

            var thread = Thread.CurrentThread;
            var originalPriority = thread.Priority;
            var prepared = RenderEngine.PrepareInputSettings(target.Path, request.PreviewSettings);
            engine.SetCancellation(cancellationToken);
            try
            {
                thread.Priority = ThreadPriority.BelowNormal;
                var rendered = engine.Render(
                    target.Path,
                    prepared,
                    request.LutPath,
                    LookPreviewPlanner.ThumbnailLongEdge,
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

    private readonly LookPreviewEnginePool lookPreviewEnginePool = new();
    private LookPreviewCoordinator<BitmapSource>? lookPreviews;
    private LookPreviewRenderTarget? activeLookRenderTarget;
    private bool wasMasterRecipePanelVisible;
    private bool wasFilmPanelVisible;
    private bool lookPreviewWindowActive = true;
    private bool lookVisibilityResyncQueued;
    private bool liveLookPreviewsEnabled = true;

    internal bool LiveLookPreviewsEnabled => liveLookPreviewsEnabled;

    private bool IsMasterRecipePanelVisible =>
        liveLookPreviewsEnabled &&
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

    private bool IsFilmPanelVisible =>
        liveLookPreviewsEnabled &&
        ShowsInspector &&
        !documentController.Closing &&
        !documentController.Settings.IsHDREditing &&
        !inspectorController.QuickPresetsVisible &&
        !inspectorController.IsLocalCategoryActive &&
        !canvasController.Transform.Active &&
        FilmPanel.Visibility == Visibility.Visible &&
        (inspectorController.IsMultiExpandActive
            ? inspectorController.IsToolExpanded(EditorAdjustmentTool.Film)
            : inspectorController.ExpandedGroup == EditorAdjustmentGroup.Looks &&
              inspectorController.ToolMode == EditorToolMode.Film);

    private bool ShouldYieldLookPreviews =>
        !lookPreviewWindowActive ||
        WindowState == WindowState.Minimized ||
        previewController.Scheduler.Busy ||
        previewResize.IsEnabled ||
        documentController.Interacting ||
        documentController.Exporting ||
        workspaceController.AiJob.State.IsRunning ||
        (documentController.Settings.ActiveAIDenoise && AIBlocksOutput) ||
        documentController.ProcessingMigrationBusy ||
        previewController.HdrModeSwitching ||
        previewController.CameraHDRPreflight;

    private LookPreviewCoordinator<BitmapSource> EnsureLookPreviews() =>
        lookPreviews ??= new LookPreviewCoordinator<BitmapSource>(
            createSession: CreateLookPreviewBatchSession,
            onPreviewReady: (item, image) =>
            {
                if (!documentController.Closing)
                    toolPaletteBuilder.SetLookPreview(item, image);
            },
            onPreviewCleared: item =>
            {
                if (!documentController.Closing)
                    toolPaletteBuilder.SetLookPreview(item, null);
            },
            onDomainReset: domain =>
            {
                if (!documentController.Closing)
                    toolPaletteBuilder.ResetLookPreviews(domain);
            },
            dispatchUi: action =>
            {
                if (Dispatcher.HasShutdownStarted || Dispatcher.HasShutdownFinished) return;
                if (Dispatcher.CheckAccess()) action();
                else _ = Dispatcher.BeginInvoke(action);
            },
            isUnderMemoryPressure: EditedPhotoPreviews.IsSystemMemoryUnderPressure,
            onEvictResources: lookPreviewEnginePool.ReleaseCached);

    private ILookPreviewBatchSession<BitmapSource> CreateLookPreviewBatchSession(string sourceId)
    {
        var target = Volatile.Read(ref activeLookRenderTarget);
        if (target == null || !string.Equals(target.SourceId, sourceId, StringComparison.Ordinal))
            return EmptyLookPreviewBatchSession.Instance;
        return new RenderEngineLookPreviewBatchSession(target, lookPreviewEnginePool);
    }

    private string? CurrentLookPreviewSourceId()
    {
        var file = documentController.File;
        if (string.IsNullOrEmpty(file)) return null;
        var identity = CurrentViewSource;
        return identity != null
            ? $"{identity.Path}|{identity.Length}|{identity.Modified}|{identity.Created}|{identity.FileID ?? ""}"
            : $"{file}|{documentController.OpenRevision}";
    }

    private HashSet<string> CollectVisibleMasterRecipeIds() =>
        CollectVisibleTileIds(
            ToolsScroller,
            MasterRecipePanel,
            toolPaletteBuilder.RecipeButtons.Where(static pair => !string.IsNullOrEmpty(pair.Key)),
            StringComparer.Ordinal);

    private HashSet<string> CollectVisibleFilmIds() =>
        CollectVisibleTileIds(
            ToolsScroller,
            FilmPanel,
            toolPaletteBuilder.OrderedFilmIds
                .Where(id => toolPaletteBuilder.FilmButtons.ContainsKey(id))
                .Select(id => new KeyValuePair<string, Button>(id, toolPaletteBuilder.FilmButtons[id])),
            StringComparer.OrdinalIgnoreCase);

    internal static HashSet<string> CollectVisibleTileIds(
        ScrollViewer scroller,
        FrameworkElement container,
        IEnumerable<KeyValuePair<string, Button>> buttons,
        StringComparer comparer)
    {
        var visible = new HashSet<string>(comparer);
        if (container.Visibility != Visibility.Visible || scroller.ViewportHeight <= 0 || scroller.ViewportWidth <= 0)
            return visible;

        foreach (var (id, button) in buttons)
        {
            if (button.Visibility != Visibility.Visible || button.ActualHeight <= 0 || button.ActualWidth <= 0)
                continue;
            try
            {
                var topLeft = button.TransformToAncestor(scroller).Transform(new Point(0, 0));
                var bottomRight = button.TransformToAncestor(scroller).Transform(new Point(button.ActualWidth, button.ActualHeight));
                var top = Math.Min(topLeft.Y, bottomRight.Y);
                var bottom = Math.Max(topLeft.Y, bottomRight.Y);
                var left = Math.Min(topLeft.X, bottomRight.X);
                var right = Math.Max(topLeft.X, bottomRight.X);
                if (bottom > 0 && top < scroller.ViewportHeight && right > 0 && left < scroller.ViewportWidth)
                    visible.Add(id);
            }
            catch (InvalidOperationException)
            {
            }
        }
        return visible;
    }

    private void QueueLookVisibilityResyncIfNeeded()
    {
        if (lookVisibilityResyncQueued || documentController.Closing || Dispatcher.HasShutdownStarted)
            return;
        lookVisibilityResyncQueued = true;
        _ = Dispatcher.BeginInvoke(DispatcherPriority.Loaded, new Action(() =>
        {
            lookVisibilityResyncQueued = false;
            if (!documentController.Closing && documentController.Ready)
                SyncLookPreviews(immediate: true);
        }));
    }

    private void OnLookViewportChanged()
    {
        if (!documentController.Ready || documentController.Closing) return;
        if (IsFilmPanelVisible || IsMasterRecipePanelVisible)
            SyncLookPreviews(immediate: true);
    }

    private void InitializeLiveLookPreviews()
    {
        liveLookPreviewsEnabled = workspaceController.InspectorPreferenceStore.ReadLiveLookPreviews();
        RefreshLiveLookPreviewToggles();
    }

    private void RefreshLiveLookPreviewToggles()
    {
        if (FilmLivePreviewToggle != null)
            FilmLivePreviewToggle.IsChecked = liveLookPreviewsEnabled;
        if (RecipeLivePreviewToggle != null)
            RecipeLivePreviewToggle.IsChecked = liveLookPreviewsEnabled;
    }

    private void LiveLookPreviewToggleClicked(object sender, RoutedEventArgs e)
    {
        var next = sender is System.Windows.Controls.Primitives.ToggleButton toggle
            ? toggle.IsChecked == true
            : !liveLookPreviewsEnabled;
        SetLiveLookPreviewsEnabled(next, persist: true);
    }

    internal void SetLiveLookPreviewsEnabled(bool enabled, bool persist = true)
    {
        liveLookPreviewsEnabled = enabled;
        if (persist)
            workspaceController.InspectorPreferenceStore.SaveLiveLookPreviews(enabled);
        RefreshLiveLookPreviewToggles();
        if (!enabled)
        {
            ClearLookPreviews();
            return;
        }
        if (documentController.Ready && !documentController.Closing)
            SyncLookPreviews(immediate: true);
    }

    private void OnLookWindowActivationChanged(bool active)
    {
        if (lookPreviewWindowActive == active) return;
        lookPreviewWindowActive = active;
        if (!documentController.Ready || documentController.Closing) return;
        SyncLookPreviews(immediate: active);
    }

    internal void SyncLookPreviews(bool immediate = false)
    {
        if (!documentController.Ready || documentController.Closing) return;

        var file = documentController.File;
        var settings = documentController.Settings;
        var sourceId = CurrentLookPreviewSourceId();
        var isRaw = file != null && PhotoInput.IsRaw(file);
        var masterKey = LookPreviewPlanner.MakeMasterRecipeKey(sourceId, settings, isRaw);
        var filmKey = LookPreviewPlanner.MakeFilmKey(sourceId, settings, isRaw, AnalogBridge.IsAvailable);

        if ((masterKey == null && filmKey == null) || file == null || sourceId == null)
        {
            Volatile.Write(ref activeLookRenderTarget, null);
            lookPreviews?.Sync(new LookPreviewSyncState(
                MasterRecipeKey: null,
                BaseSettings: null,
                MasterPanelVisible: false,
                VisibleMasterRecipeIds: null,
                FilmKey: null,
                FilmPanelVisible: false,
                OrderedFilmIds: null,
                VisibleFilmIds: null,
                YieldForPriorityWork: true,
                IsRaw: isRaw));
            return;
        }

        var masterVisible = IsMasterRecipePanelVisible;
        var filmVisible = IsFilmPanelVisible;
        if (!masterVisible && !filmVisible && lookPreviews == null)
        {
            wasMasterRecipePanelVisible = false;
            wasFilmPanelVisible = false;
            return;
        }
        var coordinator = EnsureLookPreviews();
        var panelJustOpened = (masterVisible && !wasMasterRecipePanelVisible) || (filmVisible && !wasFilmPanelVisible);
        wasMasterRecipePanelVisible = masterVisible;
        wasFilmPanelVisible = filmVisible;

        var visibleMasterIds = masterVisible ? CollectVisibleMasterRecipeIds() : null;
        var visibleFilmIds = filmVisible ? CollectVisibleFilmIds() : null;
        var orderedFilmIds = toolPaletteBuilder.OrderedFilmIds;

        // 面板刚切为可见时 WPF 可能尚未完成首次布局，延后到 Loaded 后再采集一次真实可见按钮。
        if ((filmVisible && orderedFilmIds.Count > 0 && (visibleFilmIds == null || visibleFilmIds.Count == 0)) ||
            (masterVisible && toolPaletteBuilder.RecipeButtons.Count > 1 && (visibleMasterIds == null || visibleMasterIds.Count == 0)))
        {
            QueueLookVisibilityResyncIfNeeded();
        }

        var yieldForPriority = ShouldYieldLookPreviews;
        if ((masterVisible || filmVisible) && !yieldForPriority)
        {
            var target = new LookPreviewRenderTarget(
                sourceId,
                file,
                RequestedGpuMode == 0 ? 0 : 1,
                documentController.Paths,
                workspaceController.AiDiagnostics,
                ResolveAIModelDirectory(),
                workspaceController.AiPreference.DeviceID);
            Volatile.Write(ref activeLookRenderTarget, target);
        }

        coordinator.Sync(
            new LookPreviewSyncState(
                MasterRecipeKey: masterKey,
                BaseSettings: settings,
                MasterPanelVisible: masterVisible,
                VisibleMasterRecipeIds: visibleMasterIds,
                FilmKey: filmKey,
                FilmPanelVisible: filmVisible,
                OrderedFilmIds: orderedFilmIds,
                VisibleFilmIds: visibleFilmIds,
                YieldForPriorityWork: yieldForPriority,
                IsRaw: isRaw),
            immediate: immediate || panelJustOpened);
    }

    internal void InvalidateFilmLookPreview(string? filmPath)
    {
        if (string.IsNullOrEmpty(filmPath)) return;
        lookPreviews?.InvalidateFilmItems([filmPath]);
    }

    internal void ReapplyCachedLookPreviews(LookPreviewDomain domain)
    {
        lookPreviews?.ReapplyCachedPreviews(domain);
        if (documentController.Ready && !documentController.Closing)
            SyncLookPreviews(immediate: true);
    }

    internal void ClearLookPreviews()
    {
        wasMasterRecipePanelVisible = false;
        wasFilmPanelVisible = false;
        Volatile.Write(ref activeLookRenderTarget, null);
        if (lookPreviews != null)
            lookPreviews.Clear();
        else
        {
            toolPaletteBuilder.ResetMasterRecipePreviews();
            toolPaletteBuilder.ResetFilmPreviews();
        }
        lookPreviewEnginePool.ReleaseCached();
    }

    private void DisposeLookPreviews()
    {
        wasMasterRecipePanelVisible = false;
        wasFilmPanelVisible = false;
        Volatile.Write(ref activeLookRenderTarget, null);
        lookPreviews?.Dispose();
        lookPreviewEnginePool.Dispose();
    }
}
