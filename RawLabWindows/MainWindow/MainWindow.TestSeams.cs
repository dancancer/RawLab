using System.Windows;
using System.Windows.Controls;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace RawLab.Windows;

public partial class MainWindow
{
    internal AppPaths Paths => documentController.Paths;
    internal EditStore? EditStoreInstance
    {
        get => documentController.EditStore;
        set
        {
            documentController.Persistence.RebindStore(value);
            StartStoreBackgroundMaintenance(value, takeRecoveryNotice: true);
        }
    }
    internal BatchJournal BatchJournalInstance { get => documentController.BatchJournal; set => documentController.BatchJournal = value; }
    internal AdjustmentPresetStore PresetStoreInstance { get => inspectorController.PresetStore; set => inspectorController.PresetStore = value; }
    internal Library LibraryInstance => workspaceController.Library;
    internal LookLibrary? LookLibraryInstance { get => inspectorController.LookLibrary; set => inspectorController.LookLibrary = value; }
    internal UsageAnalytics UsageAnalyticsInstance { get => documentController.UsageAnalytics; set => documentController.UsageAnalytics = value; }
    internal DesktopUpdateController DesktopUpdates => workspaceController.DesktopUpdates;
    internal AIGpuPreferenceStore AiPreferenceStoreInstance { get => workspaceController.AiPreferenceStore; set => workspaceController.AiPreferenceStore = value; }
    internal InspectorPreferenceStore InspectorPreferenceStoreInstance { get => workspaceController.InspectorPreferenceStore; set => workspaceController.InspectorPreferenceStore = value; }
    internal CaptureSharpeningDefaults CaptureSharpeningDefaultsForTests
    {
        get => documentController.CaptureSharpeningDefaults;
        set
        {
            documentController.CaptureSharpeningDefaults = value;
            previewController.InvalidateWarmSessionsAndPrefetch();
        }
    }
    internal CaptureSharpeningPreferenceStore CaptureSharpeningPreferenceStoreInstance { get => documentController.CaptureSharpeningPreferenceStore; set => documentController.CaptureSharpeningPreferenceStore = value; }
    internal InspectorExpansionMode InspectorExpansionMode => inspectorController.ExpansionMode;
    internal IReadOnlySet<EditorAdjustmentGroup> ExpandedGroupsForTests =>
        Enum.GetValues<EditorAdjustmentGroup>().Where(inspectorController.IsGroupExpanded).ToHashSet();
    internal IReadOnlySet<EditorAdjustmentTool> ExpandedToolsForTests =>
        Enum.GetValues<EditorAdjustmentTool>()
            .Where(t => InspectorExpansionRules.IsInlineSingleParameter(t)
                ? inspectorController.IsGroupExpanded(EditorAdjustmentRules.GroupFor(t))
                : inspectorController.IsToolExpanded(t))
            .ToHashSet();
    internal ParameterRow GetParameterRowForTests(EditorAdjustmentTool tool) =>
        InspectorExpansionRules.IsInlineSingleParameter(tool) || (inspectorController.IsMultiExpandActive && IsScalarParameterTool(tool))
            ? EnsureInlineScalarRow(tool)
            : OrdinaryParameter;
    internal void SetInspectorExpansionModeForTests(InspectorExpansionMode mode, bool persist = false) => SetInspectorExpansionMode(mode, persist);
    internal AIGpuPreference AiPreferenceValue { get => workspaceController.AiPreference; set => workspaceController.AiPreference = value; }
    internal AIDiagnosticStore AiDiagnosticsInstance { get => workspaceController.AiDiagnostics; set => workspaceController.AiDiagnostics = value; }
    internal RenderEngine? EngineInstance { get => previewController.Engine; set => previewController.Engine = value; }
    internal Adjustments Settings { get => documentController.Settings; set => documentController.Settings = value; }
    internal string? CurrentFile { get => documentController.File; set => documentController.File = value; }
    internal string? CurrentLut { get => documentController.Lut; set => documentController.Lut = value; }
    internal RenderedImage? CurrentResult => previewController.Result;
    internal RenderedImage? NeutralResult => previewController.NeutralResult;
    internal NeutralReferenceKey? AcceptedReference => previewController.AcceptedReference;
    internal bool RenderFailed => documentController.RenderFailed;
    internal bool ExactReady => documentController.ExactReady;
    internal bool EditDirty => documentController.EditDirty;
    internal long EditRevision => documentController.EditRevision;
    internal long OpenRevision => documentController.OpenRevision;
    internal int? ExportLongEdge { get => documentController.ExportLongEdge; set => documentController.ExportLongEdge = value; }
    internal OutputSharpening ExportOutputSharpening { get => documentController.ExportOutputSharpening; set { documentController.ExportOutputSharpening = value; RefreshExportSharpeningMenu(); } }
    internal TiffCompression ExportTiffCompression { get => documentController.ExportTiffCompression; set { documentController.ExportTiffCompression = value; RefreshExportTiffCompressionMenu(); } }
    internal ExportColorSpace ExportColorSpace { get => documentController.ExportColorSpace; set { documentController.ExportColorSpace = value; RefreshExportColorSpaceMenu(); } }
    internal bool ExportIncludeLocation { get => documentController.ExportIncludeLocation; set { documentController.ExportIncludeLocation = value; RefreshExportPrivacyMenu(); } }
    internal bool ExportIncludeSerialNumbers { get => documentController.ExportIncludeSerialNumbers; set { documentController.ExportIncludeSerialNumbers = value; RefreshExportPrivacyMenu(); } }
    internal int ExportJpegQualityValue { get => documentController.ExportJpegQualityValue; set { documentController.ExportJpegQualityValue = value; RefreshExportJpegQualityMenu(); } }
    internal string? LastExportedPath => documentController.LastExportedPath;
    internal int PreviewLongEdge { get => previewController.PreviewLongEdge; set => previewController.PreviewLongEdge = value; }
    internal int RequestedPreviewLongEdge { get => previewController.RequestedPreviewLongEdge; set => previewController.RequestedPreviewLongEdge = value; }
    internal bool PreviewDeferred => previewController.PreviewDeferred;
    internal bool Interacting { get => documentController.Interacting; set => documentController.Interacting = value; }
    internal bool ForegroundBusy { get => documentController.ForegroundBusy; set => documentController.ForegroundBusy = value; }
    internal bool ClosingFlag { get => documentController.Closing; set => documentController.Closing = value; }
    internal bool CloseFinished => documentController.CloseFinished;
    internal bool UpdateQuitApproved { get => workspaceController.UpdateQuitApproved; set => workspaceController.UpdateQuitApproved = value; }
    internal bool AutoAdjusting { get => documentController.AutoAdjusting; set => documentController.AutoAdjusting = value; }
    internal bool TransferPreparing { get => inspectorController.TransferPreparing; set => inspectorController.TransferPreparing = value; }
    internal bool AnalyticsDisposed => documentController.AnalyticsDisposed;
    internal bool ReadingFolder => workspaceController.ReadingFolder;
    internal LibraryEntry? BrowsedFolder { get => workspaceController.BrowsedFolder; set => workspaceController.BrowsedFolder = value; }
    internal BitmapSource? OpeningPreview => previewController.OpeningPreview;
    internal PhotoInfoMode PhotoInfoModeValue => documentController.PhotoInfoMode;
    internal EditorViewState ViewState => previewController.View;
    internal WorkspaceLayout WorkspaceLayoutInstance => workspaceController.WorkspaceLayout;
    internal RecentLooks RecentLooksInstance { get => inspectorController.RecentLooks; set => inspectorController.RecentLooks = value; }
    internal string RecentLooksPath { get => inspectorController.RecentLooksPath; set => inspectorController.RecentLooksPath = value; }
    internal string WorkspaceWidthsPath { get => workspaceController.WorkspaceWidthsPath; set => workspaceController.WorkspaceWidthsPath = value; }
    internal string ExportStagingDirectory { get => exportStagingDirectory; set => exportStagingDirectory = value; }
    internal string? PhotoPreviewCacheDirectory { get => workspaceController.PhotoPreviewCacheDirectory; set => workspaceController.PhotoPreviewCacheDirectory = value; }
    internal TransformDraft TransformDraft => canvasController.Transform;
    internal bool TransformPreviewReady => canvasController.TransformPreviewReady;
    internal bool HasHslAcceptedWork => canvasController.HslAcceptedWork != null;
    internal object? HslAcceptedWorkToken => canvasController.HslAcceptedWork;
    internal HslTargetInteraction HslTarget => canvasController.HslTarget;
    internal bool HslHistoryActive => canvasController.HslHistoryActive;
    internal bool HslTargetEnabled => canvasController.CanvasProbes.IsHslTarget;
    internal HslTargetAvailability? HslTargetNotice => canvasController.HslTargetNotice;
    internal object? EditGestureInstance => documentController.EditGesture;
    internal EditorToolMode ToolMode => inspectorController.ToolMode;
    internal Parameter SelectedParameter => inspectorController.SelectedParameter;
    internal ToneControlParameter? SelectedToneParameter => inspectorController.SelectedToneParameter;
    internal EditorAdjustmentGroup? ExpandedGroup { get => inspectorController.ExpandedGroup; set => inspectorController.ExpandedGroup = value; }
    internal EditorAdjustmentTool CurrentToolForTests => inspectorController.CurrentTool;
    internal int RequestedAIBackendForTests => RequestedAIBackend;
    internal bool ReferenceCurrentForTests => ReferenceCurrent;
    internal bool ViewInputBlockedForTests => ViewInputBlocked;
    internal AdjustmentTransferSession TransferSessionForTests => TransferSession;
    internal AdjustmentTransferSession? AdjustmentSessionInstance => documentController.AdjustmentSession;
    internal Dictionary<EditorAdjustmentGroup, Button> GroupButtons => toolPaletteBuilder.GroupButtons;
    internal Dictionary<EditorAdjustmentTool, (Button Button, AdjustmentRing Ring)> WorkspaceTools => toolPaletteBuilder.WorkspaceTools;
    internal Dictionary<AtmosphereParameter, (Button Button, AdjustmentRing Ring)> AtmosphereToolButtons => toolPaletteBuilder.AtmosphereToolButtons;
    internal Dictionary<string, Button> FilmButtons => toolPaletteBuilder.FilmButtons;
    internal Dictionary<string, Button> RecipeButtons => toolPaletteBuilder.RecipeButtons;
    internal PhotoEditState? CurrentEditRecord => documentController.CurrentEditRecord;
    internal ProcessingMigrationReceipt? ProcessingMigrationReceiptValue => documentController.ProcessingMigrationReceipt;
    internal Dictionary<HDRFloatImage, BitmapSource> HdrFalseColorCache => previewController.HdrFalseColorCache;
    internal DispatcherTimer PreviewResizeTimer => previewResize;
    internal DispatcherTimer EditSaveTimer => editSaveTimer;
    internal DispatcherTimer EditNoticeTimer => editNoticeTimer;
    internal DispatcherTimer ThumbnailRefreshTimer => thumbnailRefresh;
    internal DispatcherTimer PhotoFolderRefreshTimer => photoFolderRefresh;
    internal AboutWindow? AboutWindowInstance => workspaceController.AboutWindow;
    internal BatchExportWindow? BatchWindowInstance => documentController.BatchWindow;
    internal BatchSelectionWindow? CollectionWindowInstance => workspaceController.CollectionWindow;
    internal SoftwareUpdateWindow? SoftwareUpdateWindowInstance => workspaceController.SoftwareUpdateWindow;
    internal bool SchedulerBusy => previewController.Scheduler.Busy;
    internal bool SchedulerHasActive => previewController.Scheduler.Active != null;
    internal object? SchedulerPending => previewController.Scheduler.Pending;
    internal long SchedulerRevision => previewController.Scheduler.Revision;
    internal bool EmbeddedSchedulerBusy => previewController.EmbeddedScheduler.Busy;
    internal HashSet<LibraryEntry> VisibleThumbnails => workspaceController.VisibleThumbnails;
    internal bool HasPendingAllReset => inspectorController.PendingAllReset != null;
    internal InspectionSessionState InspectionState => canvasController.Inspection;
    internal void SetInspectionOverlayForTests(InspectionOverlayMode mode) { canvasController.Inspection.SelectOverlay(mode); RefreshViewingFrames(); }
    internal void PinInspectionAnchorForTests(double outX, double outY) => PinInspectionAnchor(outX, outY);
    internal void PinInspectionAnchorFromReferenceForTests(double refOutX, double refOutY) => PinInspectionAnchorFromReference(refOutX, refOutY);
    internal void UpdateInspectionHoverForTests(Point? normPoint) => UpdateInspectionHover(normPoint);
    internal void UpdateReferenceInspectionHoverForTests(Point? normPoint) => UpdateReferenceInspectionHover(normPoint);
    internal InspectionColorSample? SampleInspectionReferenceLiveForTests() => SampleInspectionReferenceLive();
    internal (double X, double Y)? InspectionReferenceDisplayPointForTests(InspectionAnchor anchor) => InspectionReferenceDisplayPoint(anchor);
    internal (double X, double Y)? InspectionReferenceLiveOutputPointForTests() =>
        canvasController.InspectionReferenceLiveOutputPoint(
            previewController.ReferenceSource,
            previewController.ReferenceSourceSize,
            previewController.ReferenceGeometrySettings,
            previewController.Result,
            documentController.Settings);
    internal Task WaitForReferenceWorkerIdleForTestsAsync() => previewController.WaitForReferenceWorkerIdleAsync();
    internal bool HasReferenceEngineForTests => previewController.HasReferenceEngineForTests;
    internal Task WaitForCaptureSharpeningMaskWorkerIdleForTestsAsync() => previewController.WaitForCaptureSharpeningMaskWorkerIdleAsync();
    internal bool HasCaptureSharpeningMaskEngineForTests => previewController.HasCaptureSharpeningMaskEngineForTests;
    internal CaptureSharpeningSettings OpenBaselineCaptureSharpeningForTests => documentController.OpenBaselineCaptureSharpening;

    internal void SetPendingAllResetForTests(string? targetFile, long targetOpenRevision, EditorAdjustmentTool tool, EditorAdjustmentGroup? group) =>
        inspectorController.PendingAllReset = targetFile == null ? null : new PendingAllReset(targetFile, targetOpenRevision, tool, group);

    internal void ClearPendingAllResetForTests() => inspectorController.PendingAllReset = null;

    internal void SelectToolForTests(EditorAdjustmentTool tool) => SelectTool(tool);
    internal void SelectGroupForTests(EditorAdjustmentGroup group) => SelectGroup(group);
    internal void MarkEditedForTests() => MarkEdited();
    internal bool SaveEditsForTests() => SaveEdits();
    internal Task<bool> FlushSaveEditsForTestsAsync() => FlushSaveEditsAsync();
    internal bool HasPendingBackgroundSave => documentController.HasPendingBackgroundSave;
    internal void ScheduleForTests(bool initialPreview = false, bool viewportOnly = false) => Schedule(initialPreview, viewportOnly);
    internal void ApplyMaskStackEditForTests(LocalMaskStackSettings next, bool commit) => ApplyMaskStackEdit(next, commit);
    internal void ApplySpotHealEditForTests(SpotHealSettings next, bool commit) => ApplySpotHealEdit(next, commit);
    internal void RefreshControlsForTests() => RefreshControls();
    internal void RefreshWorkspaceForTests() => RefreshWorkspace();
    internal void RefreshCopyLabelsForTests() => RefreshCopyLabels();
    internal void BuildResetMenuForTests() => BuildResetMenu();
    internal void BuildToolsForTests() => BuildTools();
    internal void LoadRecentLooksForTests() => LoadRecentLooks();
    internal Task BrowseFolderForTests(LibraryEntry? folder, bool reload = false) => BrowseFolder(folder, reload);
    internal bool DismissWorkspaceTransientForTests() => DismissWorkspaceTransient();
    internal LibraryEntry? ResolveContextEntryForTests(object sender) => ResolveContextEntry(sender);
    internal void AboutClickedForTests(object sender, RoutedEventArgs e) => AboutClicked(sender, e);
    internal void SetStatusForTests(string text, bool error = false) => SetStatus(text, error);
    internal void SetSaveNoticeForTests(string key, string detail, bool failed) => SetSaveNotice(key, detail, failed);
    internal void ActualClickedForTests(object sender, RoutedEventArgs e) => ActualClicked(sender, e);
    internal void FitClickedForTests(object sender, RoutedEventArgs e) => FitClicked(sender, e);
    internal void ShowBatchForTests(BatchJob job, bool autoStart = false) => ShowBatch(job, autoStart);
    internal void FinishCloseForTests() => FinishClose();
    internal void CancelParameterInputsForTests() => CancelParameterInputs();
    internal int RenderEdgeForTests(bool proxy) => RenderEdge(proxy);
    internal void BeginTransformForTests(TransformTool tool) => BeginTransform(tool);
    internal void UpdateLensDraftForTests(LensSettings value) => UpdateLensDraft(value);
    internal void UpdateGeometryDraftForTests(GeometrySettings value, bool dragging) => UpdateGeometryDraft(value, dragging);
    internal bool ApplyTransformDraftForTests() => ApplyTransformDraft();
    internal void CancelTransformDraftForTests() => CancelTransformDraft();
    internal bool ResolveTransformDraftForTests() => ResolveTransformDraft();
    internal void BeginHoldingBeforeCoreForTests(bool semanticAction) => BeginHoldingBeforeCore(semanticAction);
    internal void EndHoldingBeforeForTests() => EndHoldingBefore();
    internal void RequestResetForTests(EditorResetScope scope) => RequestReset(scope);
    internal void ExecuteResetForTests(EditorResetScope scope) => ExecuteReset(scope);
    internal void ResetAITaskForTests() => ResetAITask();
    internal void ResetMenuClickedForTests(object sender, RoutedEventArgs e) => ResetMenuClicked(sender, e);
    internal void ShowSoftwareUpdatesForTests(bool fromSettings) => ShowSoftwareUpdates(fromSettings);
    internal UpdateSessionStatus UpdateStatusForTests() => UpdateStatus();
    internal void ShowCollectionForTests() => ShowCollection();
    internal void RunPhotoHistoryForTests(bool undo) => RunPhotoHistory(undo);
    internal void AdoptSavedEditForTests(PhotoEditState saved) => AdoptSavedEdit(saved);
    internal IReadOnlyList<AdjustmentOutcome> AdoptAdjustmentOutcomesForTests(IReadOnlyList<AdjustmentOutcome> outcomes, Dictionary<string, Exception?> adopted) =>
        AdoptAdjustmentOutcomes(outcomes, adopted);
    internal Task ShowAdjustmentPreflightForTests(AdjustmentPayload payload, IEnumerable<string> paths,
        AdjustmentHistoryAction action = AdjustmentHistoryAction.Paste, string? sourceName = null) =>
        ShowAdjustmentPreflight(payload, paths, action, sourceName);
    internal void RetrySaveClickedForTests(object sender, RoutedEventArgs e) => RetrySaveClicked(sender, e);
    internal void BeginHslTargetForTests(Point point, double? keyDelta = null) => BeginHslTarget(point, keyDelta);
    internal void MoveHslTargetForTests(double delta) => MoveHslTarget(delta);
    internal void EndHslTargetForTests() => EndHslTarget();
    internal void CancelHslTargetForTests() => CancelHslTarget();
    internal void SetHslTargetModeForTests(bool enabled, int axis) => SetHslTargetMode(enabled, axis);
    internal void ExitHslTargetClickedForTests(object sender, RoutedEventArgs e) => ExitHslTargetClicked(sender, e);
    internal void BeginEditGestureForTests() => BeginEditGesture();
    internal void CancelEditGestureForTests() => CancelEditGesture();
    internal void EnsureEditorNotBusyForAgentForTests() => EnsureEditorNotBusyForAgent();

    internal void IsolateForTests(AppPaths isolatedPaths, UsageAnalytics isolatedAnalytics, string? editDirectory = null)
    {
        documentController.IsolatePaths(isolatedPaths, isolatedAnalytics, editDirectory);
        RefreshExportPrivacyMenu();
        workspaceController.DesktopUpdates.IsolateForTests(
            new UpdateStore(isolatedPaths.UpdatesDirectory),
            new UpdateDataBackup(isolatedPaths.Root, isolatedPaths.UpdatesDirectory),
            new UpdatePreferences { AutomaticCheck = false });
        UpdateNotice.Visibility = Visibility.Collapsed;
        workspaceController.PhotoPreviewCacheDirectory = isolatedPaths.EditedPhotoPreviewCacheDirectory;
        inspectorController.RecentLooksPath = isolatedPaths.RecentLooksPath;
        workspaceController.WorkspaceWidthsPath = isolatedPaths.WorkspaceWidthsPath;
        inspectorController.RecentLooks = new RecentLooks();
        inspectorController.PresetStore = new AdjustmentPresetStore(isolatedPaths.PresetsDirectory);
        exportStagingDirectory = isolatedPaths.ExportStagingDirectory;
        workspaceController.AiPreferenceStore = new AIGpuPreferenceStore(isolatedPaths.AiGpuPreferencesPath);
        workspaceController.InspectorPreferenceStore = new InspectorPreferenceStore(isolatedPaths.InspectorPreferencesPath);
        workspaceController.ScopesPreferenceStore = new ScopesPreferenceStore(isolatedPaths.ScopesPreferencesPath);
        scopesPreferences = workspaceController.ScopesPreferenceStore.Read();
        ClearScopesCache();
        SetInspectorExpansionMode(workspaceController.InspectorPreferenceStore.ReadMode(), persist: false);
        SetPhotoMargin(workspaceController.InspectorPreferenceStore.ReadPhotoMargins(), persist: false);
        InitializeLiveLookPreviews();
        workspaceController.AiDiagnostics = new AIDiagnosticStore(isolatedPaths.AiDiagnosticsDirectory);
        RebindAIModelManagerForTests(isolatedPaths);
        workspaceController.AiPreference = new AIGpuPreference();
        workspaceController.Library.SettingsPath = isolatedPaths.FoldersPath;
        workspaceController.Library.Roots.Clear();
        if (workspaceController.PhotoPreviewsInstance is { } previews && !ReferenceEquals(previews.Store, documentController.EditStore))
        {
            previews.Store.Changed -= PhotoEditChanged;
            previews.Ready -= PhotoPreviewReady;
            previews.AIPreparationChanged -= PhotoPreviewAIPreparationChanged;
            _ = previews.DisposeAsync();
            workspaceController.PhotoPreviewsInstance = null;
        }
        StartExternalStoreWatcher();
        StartStoreBackgroundMaintenance(documentController.EditStore, takeRecoveryNotice: true);
        ClearLookPreviews();
    }

    internal LookPreviewCoordinator<BitmapSource>? LookPreviewsForTests => lookPreviews;
    internal IReadOnlySet<string> VisibleFilmPreviewIdsForTests => CollectVisibleFilmIds();
    internal System.Windows.Controls.Image? TryGetFilmPreviewImageForTests(string filmId) => toolPaletteBuilder.TryGetFilmImage(filmId);
    internal System.Windows.Media.ImageSource? TryGetFilmFallbackArtworkForTests(string filmId) => toolPaletteBuilder.TryGetFilmFallbackArtwork(filmId);
    internal System.Windows.Controls.Image? TryGetMasterRecipePreviewImageForTests(string recipeId) => toolPaletteBuilder.TryGetMasterRecipeImage(recipeId);
    internal void SyncLookPreviewsForTests(bool immediate = false) => SyncLookPreviews(immediate);
    internal void InvalidateFilmLookPreviewForTests(string path) => InvalidateFilmLookPreview(path);
    internal bool LiveLookPreviewsEnabledForTests => LiveLookPreviewsEnabled;
    internal void SetLiveLookPreviewsEnabledForTests(bool enabled, bool persist = true) => SetLiveLookPreviewsEnabled(enabled, persist);

    internal bool HasActiveExternalReloadBannerForTests => ExternalReloadBanner.Visibility == Visibility.Visible;
    internal bool StoreRecoveryBannerVisibleForTests => StoreRecoveryBanner.Visibility == Visibility.Visible;
    internal string StoreRecoveryBannerTextForTests => StoreRecoveryBannerText.Text;
    internal void DismissStoreRecoveryBannerForTests() => DismissStoreRecoveryBannerClicked(this, new RoutedEventArgs());
    internal Func<string, PhotoContentChangedDecision?>? ConfirmContentChangedDecisionForTests
    {
        get => documentController.ConfirmContentChangedDecision;
        set => documentController.ConfirmContentChangedDecision = value;
    }
    internal Func<int, IReadOnlyList<string>, bool?>? ConfirmBatchContentChangedDecisionForTests
    {
        get => documentController.ConfirmBatchContentChangedDecision;
        set => documentController.ConfirmBatchContentChangedDecision = value;
    }
    internal bool HasUnsavedManualDraftForTests => HasUnsavedManualDraft;
    internal void ReloadExternalUpdateForTests() => ReloadExternalUpdate();
    internal void KeepManualDraftOnExternalUpdateForTests() => KeepManualDraftOnExternalUpdate();
    internal void HandleExternalPresetsFileChangeForTests() => HandleExternalPresetsFileChange();
    internal void HandleExternalEditsFileChangeForTests() => HandleExternalEditsFileChange();
    internal void StopExternalStoreWatcherForTests() => documentController.StopExternalStoreWatcher();
    internal EditedPhotoPreviews? PhotoPreviewsForTests() => PhotoPreviews();
    internal bool CanRemoveDownloadedAIModelForTests => CanRemoveDownloadedAIModel;
    internal ScopesPreferenceStore ScopesPreferenceStoreInstance { get => workspaceController.ScopesPreferenceStore; set => workspaceController.ScopesPreferenceStore = value; }
    internal ScopesPanel ScopesPanelForTests => ScopesPanelHost;
    internal ScrollViewer DiagnosticsScrollerForTests => DiagnosticsScroller;
    internal ScopeCardPreferences ScopesPreferencesForTests => scopesPreferences;
    internal ScopesSnapshot? ScopesSnapshotForTests => scopesSnapshot;
    internal IReadOnlyList<ToneCurveScopeLocus> ToneCurveScopeLociForTests => toneCurveScopeLoci;
    internal int ScopesCachedImageCountForTests => scopesCoordinator.CachedImageCountForTests;
    internal void SetScopesPanelExpandedForTests(bool expanded) => SetScopesPanelExpanded(expanded);
    internal void SetScopesComparisonSideForTests(ScopeComparisonSide side) => SetScopesComparisonSide(side);
    internal void ToggleScopeCardCollapsedForTests(ScopeCardKind kind) => ToggleScopeCardCollapsed(kind);
    internal void MoveScopeCardForTests(ScopeCardKind kind, int offset) => MoveScopeCard(kind, offset);
    internal void RefreshScopesForTests() => RefreshScopesIfNeeded();
    internal System.Windows.Controls.Button ApplyRecipeFromOriginalButtonForTests => ApplyRecipeFromOriginalButton;
    internal bool ApplyMasterRecipeFromOriginalForTests() => ApplyMasterRecipeFromOriginal();
    internal void HandleInspectionAnchorCanvasTapForTests(int indexOneBased, bool altPressed = false) => HandleInspectionAnchorCanvasTap(indexOneBased, altPressed);
    internal bool TryRemoveDownloadedAIModelForTests() => RemoveDownloadedAIModelCore();
    internal void SetAIModelManagerForTests(AIModelPackageManager manager)
    {
        DetachAIModelManager(workspaceController.AiModelManager);
        workspaceController.AiModelManager.CancelDownload();
        workspaceController.AiModelManager = manager;
        AttachAIModelManager(workspaceController.AiModelManager);
        RefreshControls();
    }
}
