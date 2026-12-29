using System.IO;

namespace RawLab.Windows;

internal sealed record EditGestureState(string Path, long OpenRevision, SavedEdit Before, bool WasDirty);

internal sealed record PendingProcessingMigration(
    string Path,
    OriginalIdentity Source,
    SavedEdit Before,
    AdjustmentSnapshot ExpectedSettings,
    string? ExpectedLook,
    OriginalIdentity? LookIdentity,
    long Opened,
    long Revision,
    Native.ProcessingMigrationResult Result,
    CancellationTokenSource Cancellation);

internal sealed partial class EditorDocumentController : IDisposable
{
    private AppPaths appPaths;
    private readonly EditorPersistenceCoordinator persistence;
    private Adjustments settings = new();
    private string? file;
    private string? lut;
    private bool ready, syncing, interacting, foregroundBusy, closing, closeFinished, exactReady, renderFailed, autoExposing;
    private int? exportLongEdge;
    private OutputSharpening exportOutputSharpening = OutputSharpening.Off;
    private TiffCompression exportTiffCompression = TiffCompression.Deflate;
    private ExportColorSpace exportColorSpace = ExportColorSpace.Srgb;
    private ExportPreferenceStore exportPreferenceStore;
    private bool exportIncludeLocation, exportIncludeSerialNumbers;
    private int exportJpegQuality = ExportJpegQuality.Default;
    private string? lastExportedPath;
    private PhotoInfo? photoInfo;
    private PhotoInfoMode photoInfoMode;
    private long photoInfoRevision;
    private UsageAnalytics usageAnalytics;
    private DiagnosticSessionStore diagnosticSession;
    private bool startupReported, analyticsDisposed;
    private long photoImportReportedRevision;
    private BatchJournal batchJournal;
    private BatchJob? previousBatch;
    private BatchExportWindow? batchWindow;
    private bool updateJournalLoadFailed;
    private string? saveNoticeKey;
    private EditGestureState? editGesture;
    private ExternalStoreWatcher? externalStoreWatcher;
    private CancellationTokenSource? processingMigrationCancellation;
    private ProcessingMigrationReceipt? processingMigrationReceipt;
    private bool processingMigrationBusy;
    private PendingProcessingMigration? processingMigrationPending;

    internal Func<string, Exception, bool>? ConfirmUnusableRecordReset { get; set; }

    internal EditorDocumentController(
        AppPaths appPaths,
        UsageAnalytics usageAnalytics,
        EditStore? editStore,
        Func<EditStore> storeFactory,
        Action<Action>? scheduleUi,
        BatchJournal? batchJournal = null,
        DiagnosticSessionStore? diagnosticSession = null)
    {
        this.appPaths = appPaths ?? throw new ArgumentNullException(nameof(appPaths));
        this.usageAnalytics = usageAnalytics ?? throw new ArgumentNullException(nameof(usageAnalytics));
        this.persistence = new EditorPersistenceCoordinator(editStore, storeFactory, scheduleUi);
        this.batchJournal = batchJournal ?? new BatchJournal(this.appPaths.BatchDirectory);
        this.diagnosticSession = diagnosticSession ?? new DiagnosticSessionStore(this.appPaths.DiagnosticsDirectory);
        this.exportPreferenceStore = new ExportPreferenceStore(this.appPaths.ExportPreferencesPath);
        var privacyPreferences = this.exportPreferenceStore.Read();
        this.exportIncludeLocation = privacyPreferences.IncludeLocation;
        this.exportIncludeSerialNumbers = privacyPreferences.IncludeSerialNumbers;
        this.exportJpegQuality = ExportJpegQuality.Clamp(privacyPreferences.JpegQuality);
        InitCaptureSharpeningPreferences(this.appPaths);
    }

    internal AppPaths Paths { get => appPaths; set => appPaths = value; }
    internal EditorPersistenceCoordinator Persistence => persistence;
    internal EditStore? EditStore => persistence.Store;
    internal AdjustmentTransferSession? AdjustmentSession => persistence.AdjustmentSession;
    internal AdjustmentTransferSession TransferSession => persistence.EnsureTransferSession();
    internal PhotoEditState? CurrentEditRecord => persistence.CurrentRecord;
    internal long OpenRevision => persistence.OpenRevision;
    internal long EditRevision => persistence.EditRevision;
    internal bool EditDirty => persistence.EditDirty;
    internal bool PendingMigrationReceiptClear => persistence.PendingMigrationReceiptClear;
    internal bool HasPendingEditSaves => persistence.HasPendingSaves;
    internal bool HasPendingBackgroundSave => persistence.HasPendingBackgroundSave;

    internal Adjustments Settings { get => settings; set => settings = value; }
    internal string? File { get => file; set => file = value; }
    internal string? Lut { get => lut; set => lut = value; }
    internal bool Ready { get => ready; set => ready = value; }
    internal bool Syncing { get => syncing; set => syncing = value; }
    internal bool Interacting { get => interacting; set => interacting = value; }
    internal bool ForegroundBusy { get => foregroundBusy; set => foregroundBusy = value; }
    internal bool Closing { get => Volatile.Read(ref closing); set => Volatile.Write(ref closing, value); }
    internal bool CloseFinished { get => closeFinished; set => closeFinished = value; }
    internal bool AnalyticsDisposed { get => analyticsDisposed; set => analyticsDisposed = value; }
    internal bool ExactReady { get => exactReady; set => exactReady = value; }
    internal bool RenderFailed { get => renderFailed; set => renderFailed = value; }
    internal bool AutoExposing { get => autoExposing; set => autoExposing = value; }
    internal bool Exporting => foregroundBusy || batchWindow?.Busy == true;

    internal int? ExportLongEdge { get => exportLongEdge; set => exportLongEdge = value; }
    internal OutputSharpening ExportOutputSharpening { get => exportOutputSharpening; set => exportOutputSharpening = value; }
    internal TiffCompression ExportTiffCompression { get => exportTiffCompression; set => exportTiffCompression = value; }
    internal ExportColorSpace ExportColorSpace { get => exportColorSpace; set => exportColorSpace = value; }
    internal bool ExportIncludeLocation
    {
        get => exportIncludeLocation;
        set
        {
            if (exportIncludeLocation == value) return;
            exportIncludeLocation = value;
            exportPreferenceStore.Write(new ExportPrivacyPreferences(exportIncludeLocation, exportIncludeSerialNumbers, exportJpegQuality));
        }
    }
    internal bool ExportIncludeSerialNumbers
    {
        get => exportIncludeSerialNumbers;
        set
        {
            if (exportIncludeSerialNumbers == value) return;
            exportIncludeSerialNumbers = value;
            exportPreferenceStore.Write(new ExportPrivacyPreferences(exportIncludeLocation, exportIncludeSerialNumbers, exportJpegQuality));
        }
    }
    internal int ExportJpegQualityValue
    {
        get => exportJpegQuality;
        set
        {
            var clamped = ExportJpegQuality.Clamp(value);
            if (exportJpegQuality == clamped) return;
            exportJpegQuality = clamped;
            exportPreferenceStore.Write(new ExportPrivacyPreferences(exportIncludeLocation, exportIncludeSerialNumbers, exportJpegQuality));
        }
    }
    internal string? LastExportedPath { get => lastExportedPath; set => lastExportedPath = value; }
    internal PhotoInfo? PhotoInfo { get => photoInfo; set => photoInfo = value; }
    internal PhotoInfoMode PhotoInfoMode { get => photoInfoMode; set => photoInfoMode = value; }
    internal long PhotoInfoRevision { get => photoInfoRevision; set => photoInfoRevision = value; }

    internal UsageAnalytics UsageAnalytics { get => usageAnalytics; set => usageAnalytics = value; }
    internal DiagnosticSessionStore DiagnosticSession { get => diagnosticSession; set => diagnosticSession = value; }
    internal bool StartupReported { get => startupReported; set => startupReported = value; }
    internal long PhotoImportReportedRevision { get => photoImportReportedRevision; set => photoImportReportedRevision = value; }

    internal BatchJournal BatchJournal { get => batchJournal; set => batchJournal = value; }
    internal BatchJob? PreviousBatch { get => previousBatch; set => previousBatch = value; }
    internal BatchExportWindow? BatchWindow { get => batchWindow; set => batchWindow = value; }
    internal BatchJob? CurrentBatch => batchWindow?.Job ?? previousBatch;
    internal bool UpdateJournalLoadFailed { get => updateJournalLoadFailed; set => updateJournalLoadFailed = value; }
    internal string? SaveNoticeKey { get => saveNoticeKey; set => saveNoticeKey = value; }
    internal EditGestureState? EditGesture { get => editGesture; set => editGesture = value; }

    internal ProcessingMigrationReceipt? ProcessingMigrationReceipt
    {
        get => processingMigrationReceipt;
        set => processingMigrationReceipt = value;
    }

    internal bool ProcessingMigrationBusy
    {
        get => processingMigrationBusy;
        set => processingMigrationBusy = value;
    }

    internal PendingProcessingMigration? ProcessingMigrationPending
    {
        get => processingMigrationPending;
        set => processingMigrationPending = value;
    }

    internal CancellationTokenSource? ProcessingMigrationCancellation
    {
        get => processingMigrationCancellation;
        set => processingMigrationCancellation = value;
    }

    internal bool HasUnsavedManualDraft(bool transformActive, bool saveTimerEnabled, bool hasPendingParameterInput) =>
        EditDirty || transformActive || editGesture != null || interacting || saveTimerEnabled ||
        HasPendingEditSaves || hasPendingParameterInput;

    internal string? CurrentLookIdentity(LookLibrary? lookLibrary)
    {
        if (settings.Recipe is { } recipe) return "recipe:" + recipe.Id;
        if (lut != null && MasterRecipe.All.FirstOrDefault(r =>
                (r.LutPath != null && StringComparer.OrdinalIgnoreCase.Equals(r.LutPath, lut)) ||
                (r.LegacyLutPath != null && StringComparer.OrdinalIgnoreCase.Equals(r.LegacyLutPath, lut))) is { } independent)
            return "recipe-lut:" + independent.Id;
        if (lut != null && StringComparer.OrdinalIgnoreCase.Equals(Path.GetDirectoryName(lut), Path.Combine(AppContext.BaseDirectory, "LUTs")))
            return "builtin:" + Path.GetFileName(lut);
        return lookLibrary?.IdentityForPath(lut) ?? lut;
    }

    internal string? ResolveLook(SavedEdit saved, LookLibrary? lookLibrary)
    {
        if (saved.Settings.MasterRecipeID is { } recipe)
            return MasterRecipe.Find(recipe)?.LutPathForVersion(saved.Settings.MasterRecipeSettingsVersion);
        if (saved.Look?.StartsWith("recipe-lut:", StringComparison.Ordinal) == true)
            return MasterRecipe.Find(saved.Look[11..])?.LegacyLutPath ?? saved.Look;
        if (saved.Look?.StartsWith("builtin:", StringComparison.Ordinal) == true)
            return Path.Combine(AppContext.BaseDirectory, "LUTs", Path.GetFileName(saved.Look[8..]));
        return lookLibrary?.ResolveIdentity(saved.Look) ?? saved.Look;
    }

    internal SavedEdit CaptureCurrentEdit(Func<OriginalIdentity> getOrReadViewSource, LookLibrary? lookLibrary) =>
        new(getOrReadViewSource(), settings.Capture(), CurrentLookIdentity(lookLibrary));

    internal (SavedEdit Candidate, SavedEdit? DefaultEdit) CaptureEditForSave(
        Func<OriginalIdentity> getOrReadViewSource,
        LookLibrary? lookLibrary)
    {
        var capturedPath = file!;
        var candidate = new SavedEdit(getOrReadViewSource(), settings.Capture(), CurrentLookIdentity(lookLibrary));
        var before = CurrentEditRecord ?? new PhotoEditState(candidate.Identity, null);
        SavedEdit? defaultEdit = null;
        if (before.Edit == null)
        {
            var defaults = PrepareOpenBaselineDefaultSettings(capturedPath);
            defaults.ResolveWhiteBalance(settings.AsShot);
            defaultEdit = new(candidate.Identity, defaults.Capture(), null);
        }
        return (candidate, defaultEdit);
    }

    internal void MarkEdited(
        bool clearMigrationReceipt,
        Action cancelMigration,
        Action cancelQuickPresetIfPreparing,
        Action clearTransferNoticesOnUserEdit,
        Action clearSaveNoticeIfNotFailed,
        Action stopSaveTimer,
        Action enqueueSave)
    {
        cancelMigration();
        cancelQuickPresetIfPreparing();
        var canPersist = ready && !syncing && file != null;
        if (!canPersist)
        {
            persistence.AdvanceEditRevision();
            return;
        }
        clearTransferNoticesOnUserEdit();
        persistence.MarkEdited(canPersist: true, clearMigrationReceipt);
        clearSaveNoticeIfNotFailed();
        stopSaveTimer();
        if (!interacting) enqueueSave();
    }

    internal Task<bool> EnqueueSaveEditsAsync(
        bool clearMigrationReceipt,
        Action stopSaveTimer,
        Func<OriginalIdentity> getOrReadViewSource,
        LookLibrary? lookLibrary,
        Action<EditSaveSuccess> onApplied,
        Action<EditSaveFailure> onFailed,
        Action onDeferredReloadReady,
        Action<string, string, bool> setSaveNotice)
    {
        stopSaveTimer();
        if (editGesture != null && interacting)
            return persistence.LastPendingSaveTask ?? Task.FromResult(true);
        if (!EditDirty || file == null)
            return persistence.LastPendingSaveTask ?? Task.FromResult(true);

        editGesture = null;
        try
        {
            return persistence.EnqueueSaveAsync(
                () => CaptureEditForSave(getOrReadViewSource, lookLibrary),
                clearMigrationReceipt,
                onApplied,
                onFailed,
                onDeferredReloadReady);
        }
        catch (Exception error)
        {
            setSaveNotice("调整未保存 · 重试", AdjustmentTransferPresentation.Detail(error), true);
            return Task.FromResult(false);
        }
    }

    internal Task<bool> FlushSaveEditsAsync(
        Action stopSaveTimer,
        Func<OriginalIdentity> getOrReadViewSource,
        LookLibrary? lookLibrary,
        Action<EditSaveSuccess> onApplied,
        Action<EditSaveFailure> onFailed,
        Action onDeferredReloadReady)
    {
        stopSaveTimer();
        return persistence.FlushAsync(
            () => CaptureEditForSave(getOrReadViewSource, lookLibrary),
            pauseForInteractiveGesture: editGesture != null && interacting,
            onApplied,
            onFailed,
            onDeferredReloadReady);
    }

    internal bool SaveEditsSync(
        bool clearMigrationReceipt,
        Action stopSaveTimer,
        Func<OriginalIdentity> getOrReadViewSource,
        LookLibrary? lookLibrary,
        Action<EditSaveSuccess> onApplied,
        Action<EditSaveFailure> onFailed,
        Action onDeferredReloadReady,
        Action<string, string, bool> setSaveNotice)
    {
        stopSaveTimer();
        if (editGesture != null && interacting) return true;
        try
        {
            var ok = persistence.SaveSync(
                () => CaptureEditForSave(getOrReadViewSource, lookLibrary),
                clearMigrationReceipt,
                pauseForInteractiveGesture: false,
                onApplied,
                onFailed,
                onDeferredReloadReady);
            if (ok) editGesture = null;
            return ok;
        }
        catch (Exception error)
        {
            setSaveNotice("调整未保存 · 重试", AdjustmentTransferPresentation.Detail(error), true);
            return false;
        }
    }

    internal AdjustmentOutcome CommitCurrentEdit(
        AdjustmentSnapshot snapshot,
        Func<OriginalIdentity> getOrReadViewSource,
        LookLibrary? lookLibrary,
        Action<EditSaveSuccess> onApplied,
        Action<EditSaveFailure> onFailed,
        Action onDeferredReloadReady)
    {
        if (file == null) throw new InvalidOperationException("No photo is open.");
        var candidate = new SavedEdit(getOrReadViewSource(), snapshot, CurrentLookIdentity(lookLibrary));
        var before = CurrentEditRecord ?? new PhotoEditState(candidate.Identity, null);
        SavedEdit? defaultEdit = null;
        if (before.Edit == null)
        {
            var defaults = PrepareOpenBaselineDefaultSettings(file);
            defaults.ResolveWhiteBalance(settings.AsShot);
            defaultEdit = new(candidate.Identity, defaults.Capture(), null);
        }
        return persistence.CommitSynchronously(
            candidate,
            defaultEdit,
            clearMigrationReceipt: false,
            onApplied,
            onFailed,
            onDeferredReloadReady);
    }

    internal AdjustmentOutcome CommitResetEdit(
        AdjustmentSnapshot snapshot,
        Func<OriginalIdentity> getOrReadViewSource,
        LookLibrary? lookLibrary,
        Action<EditSaveSuccess> onApplied,
        Action<EditSaveFailure> onFailed,
        Action onDeferredReloadReady)
    {
        if (file == null) throw new InvalidOperationException("No photo is open.");
        var (candidate, defaultEdit) = CaptureEditForSave(getOrReadViewSource, lookLibrary);
        candidate = candidate with { Settings = snapshot };
        return persistence.CommitSynchronously(
            candidate,
            defaultEdit,
            clearMigrationReceipt: true,
            onApplied,
            onFailed,
            onDeferredReloadReady);
    }

    internal EditorResetTransaction? PrepareReset(
        EditorResetScope scope,
        Func<OriginalIdentity> getOrReadViewSource,
        LookLibrary? lookLibrary,
        EditorResetContext resetContext)
    {
        if (!ready || syncing || file == null || Closing || Exporting) return null;
        try
        {
            return EditorResetTransaction.Prepare(
                scope,
                file,
                OpenRevision,
                EditRevision,
                CaptureCurrentEdit(getOrReadViewSource, lookLibrary),
                resetContext);
        }
        catch (Exception error) when (PreviewFallback.IsFileIdentityFailure(error))
        {
            return null;
        }
    }

    internal bool CommitReset(
        EditorResetTransaction prepared,
        long expectedRevision,
        Func<OriginalIdentity> getOrReadViewSource,
        LookLibrary? lookLibrary,
        EditorResetContext resetContext,
        Action<SavedEdit, SavedEdit> onCommitApplied)
    {
        if (!ready || syncing || file == null || Closing || Exporting || EditRevision != expectedRevision) return false;
        SavedEdit current;
        try { current = CaptureCurrentEdit(getOrReadViewSource, lookLibrary); }
        catch (Exception error) when (PreviewFallback.IsFileIdentityFailure(error)) { return false; }
        return prepared.TryCommit(file, OpenRevision, EditRevision, current, resetContext, candidate => onCommitApplied(current, candidate));
    }

    internal (PhotoEditState Record, Adjustments Settings) LoadEditsForOpen(
        string input,
        Func<string, Exception, bool> confirmReset)
    {
        var activeStore = persistence.EnsureStore();
        PhotoEditState nextRecord;
        Adjustments nextSettings;
        try
        {
            nextRecord = activeStore.ReadState(input);
            nextSettings = nextRecord.Edit?.Settings.Restore() ?? PrepareNewPhotoDefaultSettings(input);
            if (nextRecord.Edit != null && nextSettings.IsHDREditing)
            {
                nextSettings.RequireActiveHDRDecodeVersion();
                var proRAW = PhotoInput.IsRaw(input) &&
                    PhotoInput.ProbeCameraRaw(input, out var info, nextSettings.Processing.Version) == HDRProbeState.Supported
                    ? info?.IsProRAW
                    : false;
                if (nextSettings.ProRAWDecodeVersion != null) nextSettings.RequireHDRDecodeVersion(proRAW == true);
                else if (proRAW == true) nextSettings.RequireActiveHDRDecodeVersion(true);
            }
        }
        catch (Exception error) when (error is UnusableEditRecordException or HDRModeException { Failure: HDRModeFailure.InvalidSettings })
        {
            if (!confirmReset(input, error)) throw;
            nextRecord = TransferSession.ResetToUnmodified(input);
            nextSettings = PrepareNewPhotoDefaultSettings(input);
        }
        return (nextRecord, nextSettings);
    }

    internal (PhotoEditState Record, bool HasSavedEdit) ApplyRestoredEdits(
        string input,
        LookLibrary? lookLibrary,
        Func<string, Exception, bool> confirmReset)
    {
        var openRepair = TransferSession.RepairLegacyNormalX3fOnOpen(
            input,
            path => LoadEditsForOpen(path, confirmReset));
        if (openRepair.WriteError is { } writeError)
        {
            diagnosticSession.RecordError("editPersistence", "repairLegacyNormalX3fOnOpen", writeError);
            System.Diagnostics.Trace.TraceWarning(
                "RawLab edit store failed to persist auto-repaired legacy normal X3F record ({0}: {1})",
                writeError.GetType().Name,
                DiagnosticSessionStore.CleanText(writeError.Message));
        }
        var (nextRecord, nextSettings, _) = openRepair;
        var saved = nextRecord.Edit;
        var activeStore = persistence.EnsureStore();
        persistence.ApplyRestoredOpenState(input, nextRecord);
        processingMigrationReceipt = activeStore.ReadProcessingMigration(input);
        editGesture = null;
        openBaselineCaptureSharpening = ResolveOpenBaselineCaptureSharpening(input, saved, nextSettings, captureSharpeningDefaults.ToNewRawSettings());
        openBaselineWaveletDenoise = ResolveOpenBaselineWaveletDenoise(input, saved, nextSettings);
        settings = nextSettings;
        lut = saved == null ? null : ResolveLook(saved, lookLibrary);
        return (nextRecord, saved != null);
    }

    internal void BeginEditGesture(
        bool transformActive,
        Action cancelPreviousGesture,
        Func<OriginalIdentity> getOrReadViewSource,
        LookLibrary? lookLibrary,
        Action<string, string, bool> setSaveNotice)
    {
        if (!ready || syncing || file == null || transformActive || Closing || Exporting) return;
        if (editGesture != null) cancelPreviousGesture();
        try { editGesture = new(file, OpenRevision, CaptureCurrentEdit(getOrReadViewSource, lookLibrary), EditDirty); }
        catch (Exception error) { setSaveNotice("调整未保存 · 重试", error.Message, true); }
    }

    internal bool CancelEditGesture(
        LookLibrary? lookLibrary,
        Action stopSaveTimer,
        Action clearTransferNotices,
        Action refreshControls,
        Func<bool> coversMaskChange,
        Action schedule,
        Action enqueueSave)
    {
        var wasInteracting = interacting;
        interacting = false;
        if (editGesture is not { } gesture)
        {
            if (wasInteracting) refreshControls();
            return false;
        }
        editGesture = null;
        stopSaveTimer();
        if (file != gesture.Path || OpenRevision != gesture.OpenRevision) return true;
        var (previous, previousLut) = (settings, lut);
        var aiEnabled = settings.ActiveAIDenoise;
        var aiChanged = aiEnabled != gesture.Before.Settings.ActiveAIDenoise;
        settings = gesture.Before.Settings.Restore();
        settings.ActiveAIDenoise = aiEnabled;
        lut = ResolveLook(gesture.Before, lookLibrary);
        persistence.RevertGesture(gesture.WasDirty, aiChanged);
        clearTransferNotices();
        refreshControls();
        if (!OnlyMasksChangedFrom(previous, previousLut) || !coversMaskChange()) schedule();
        if (aiChanged && !Closing) enqueueSave();
        return true;
    }

    internal void StartExternalStoreWatcher(
        string presetsRegistryPath,
        Action<Action> dispatchUi,
        Action onPresetsChanged,
        Action onEditsChanged)
    {
        externalStoreWatcher?.Dispose();
        var editsPath = Path.GetFullPath(EditStore?.RegistryPath ?? Path.Combine(appPaths.EditsDirectory, "edits.json"));
        var presetsPath = Path.GetFullPath(presetsRegistryPath);

        externalStoreWatcher = new ExternalStoreWatcher([editsPath, presetsPath], changedPath =>
        {
            dispatchUi(() =>
            {
                if (Closing) return;
                if (StringComparer.OrdinalIgnoreCase.Equals(changedPath, presetsPath))
                    onPresetsChanged();
                else if (StringComparer.OrdinalIgnoreCase.Equals(changedPath, editsPath))
                    onEditsChanged();
            });
        });
    }

    internal ExternalReloadResult FlushDeferredExternalEditsCheckIfNeeded(
        Func<(SavedEdit? CurrentUi, bool HasUnsavedManualDraft, (double Temperature, double Tint)? AsShot)> captureUiState,
        Action onStoreReadAttempt)
    {
        if (Closing) return new ExternalReloadResult(ExternalReloadAction.None, persistence.ExternalReloadBanner);
        return persistence.FlushDeferredExternalReload(captureUiState, onStoreReadAttempt);
    }

    internal ExternalReloadResult HandleExternalEditsFileChange(
        Func<(SavedEdit? CurrentUi, bool HasUnsavedManualDraft, (double Temperature, double Tint)? AsShot)> captureUiState,
        Action onStoreReadAttempt)
    {
        if (Closing) return new ExternalReloadResult(ExternalReloadAction.None, persistence.ExternalReloadBanner);
        return persistence.HandleExternalEditsChange(captureUiState, onStoreReadAttempt);
    }

    internal ExternalReloadResult EvaluateExternalEditsRecord(
        PhotoEditState diskRecord,
        PathStatStamp? stamp,
        (SavedEdit? CurrentUi, bool HasUnsavedManualDraft, (double Temperature, double Tint)? AsShot) uiState) =>
        persistence.EvaluateExternalEditsRecord(diskRecord, stamp, uiState.CurrentUi, uiState.HasUnsavedManualDraft, uiState.AsShot);

    internal ExternalReloadResult ReloadExternalUpdate() => persistence.RequestExternalReloadAccept();

    internal void KeepManualDraftOnExternalUpdate() => persistence.KeepManualDraft();

    internal void ClearExternalReloadOnSourceChange() => persistence.ClearExternalReloadOnSourceChange();

    internal void CancelProcessingMigration()
    {
        processingMigrationCancellation?.Cancel();
        processingMigrationCancellation = null;
        processingMigrationPending = null;
        processingMigrationBusy = false;
    }

    internal void ClearProcessingMigrationReceiptState() => processingMigrationReceipt = null;

    internal sealed record MigrationHost(
        Func<int> GetRequestedGpuMode,
        Func<bool> IsLookAvailable,
        Func<OriginalIdentity?> GetCurrentViewSource,
        Func<int, RenderEngine> CreateRenderEngine,
        Func<bool> IsTransformActive,
        Func<bool> IsAiRunning,
        Func<bool> HasPreviewResult,
        Action<Action> DispatchUi,
        Action RefreshProcessingMigrationControls,
        Action RefreshControls,
        Action Schedule,
        Action ResetAITask,
        Action<Exception> Report,
        Action FlushDeferredExternalEditsCheckIfNeeded);

    internal void BeginProcessingMigration(string path, MigrationHost host)
    {
        var gpu = host.GetRequestedGpuMode();
        if (processingMigrationBusy || Closing || Exporting ||
            EditDirty || file != path ||
            CurrentEditRecord?.Edit is not { } before ||
            !ProcessingMigration.ShouldAttempt(before, processingMigrationReceipt, gpu) ||
            !host.IsLookAvailable())
            return;
        var source = before.Identity;
        if (host.GetCurrentViewSource() is { } cachedSource && !source.SameFile(cachedSource)) return;
        var snapshot = settings.Clone();
        var expectedSettings = snapshot.Capture();
        var opened = OpenRevision;
        var revision = EditRevision;
        var expectedLook = lut;
        var cancellation = new CancellationTokenSource();
        processingMigrationCancellation = cancellation;
        processingMigrationBusy = true;
        host.RefreshProcessingMigrationControls();
        _ = Task.Run(() =>
        {
            try
            {
                if (!source.SameFile(OriginalIdentity.Read(path))) return;
                var lookIdentity = expectedLook == null ? null : OriginalIdentity.Read(expectedLook);
                using var worker = host.CreateRenderEngine(gpu);
                var result = worker.MigrateProcessing(path, snapshot, expectedLook, cancellation.Token);
                if (!source.SameFile(OriginalIdentity.Read(path)) ||
                    (lookIdentity != null && !lookIdentity.SameFile(OriginalIdentity.Read(expectedLook!))))
                    return;
                host.DispatchUi(() => FinishProcessingMigration(path, source, before, expectedSettings, expectedLook, lookIdentity, opened, revision, result, cancellation, host));
            }
            catch (OperationCanceledException)
            {
                host.DispatchUi(() =>
                {
                    if (processingMigrationCancellation == cancellation)
                    {
                        CancelProcessingMigration();
                        host.RefreshProcessingMigrationControls();
                    }
                });
            }
            catch (Exception error)
            {
                host.DispatchUi(() => FailProcessingMigration(path, opened, revision, cancellation, error, host));
            }
        }, cancellation.Token);
    }

    internal bool MigrationIsCurrent(
        string path,
        OriginalIdentity source,
        SavedEdit before,
        AdjustmentSnapshot expectedSettings,
        string? expectedLook,
        OriginalIdentity? lookIdentity,
        long opened,
        long revision,
        MigrationHost host)
    {
        if (Closing || file != path || OpenRevision != opened ||
            EditRevision != revision || EditDirty ||
            editGesture != null || host.IsTransformActive() || Exporting ||
            host.IsAiRunning() || lut != expectedLook ||
            CurrentEditRecord?.Edit is not { } current || !current.SameAs(before)) return false;
        try
        {
            var currentSettings = settings.Capture();
            currentSettings = currentSettings with { AsShotTemperature = expectedSettings.AsShotTemperature, AsShotTint = expectedSettings.AsShotTint };
            if (!currentSettings.SameAs(expectedSettings)) return false;
        }
        catch (InvalidDataException) { return false; }
        if (host.GetCurrentViewSource() is not { } currentSource || !source.SameFile(currentSource)) return false;
        return lookIdentity == null ||
            (host.IsLookAvailable() && ViewSourceState.TryReadIdentity(lookIdentity.Path) is { } currentLook && lookIdentity.SameFile(currentLook));
    }

    internal async void FinishProcessingMigration(
        string path,
        OriginalIdentity source,
        SavedEdit before,
        AdjustmentSnapshot expectedSettings,
        string? expectedLook,
        OriginalIdentity? lookIdentity,
        long opened,
        long revision,
        Native.ProcessingMigrationResult nativeResult,
        CancellationTokenSource cancellation,
        MigrationHost host)
    {
        if (processingMigrationCancellation != cancellation) return;
        if (!MigrationIsCurrent(path, source, before, expectedSettings, expectedLook, lookIdentity, opened, revision, host))
        {
            processingMigrationCancellation = null;
            processingMigrationBusy = false;
            host.RefreshProcessingMigrationControls();
            return;
        }
        if (!host.HasPreviewResult() || !exactReady)
        {
            processingMigrationPending = new(path, source, before, expectedSettings, expectedLook, lookIdentity, opened, revision, nativeResult, cancellation);
            host.RefreshProcessingMigrationControls();
            return;
        }
        try
        {
            var isRejected = ProcessingMigration.IsRejectedResult(before, nativeResult);
            SavedEdit? candidate = null;
            if (!isRejected && !(ProcessingMigration.TryBuildCandidate(before, nativeResult, out candidate) && candidate != null))
            {
                processingMigrationCancellation = null;
                processingMigrationBusy = false;
                host.RefreshProcessingMigrationControls();
                return;
            }
            var targetEdit = isRejected ? before : candidate!;
            var status = isRejected ? ProcessingMigrationReceipt.Kept : ProcessingMigrationReceipt.Migrated;
            var outcome = await persistence.CommitProcessingMigrationAsync(
                source,
                before,
                targetEdit,
                status,
                path,
                () => processingMigrationCancellation == cancellation &&
                      MigrationIsCurrent(path, source, before, expectedSettings, expectedLook, lookIdentity, opened, revision, host),
                host.FlushDeferredExternalEditsCheckIfNeeded);
            if (!outcome.Applied)
            {
                if (processingMigrationCancellation == cancellation)
                {
                    processingMigrationCancellation = null;
                    processingMigrationBusy = false;
                    host.RefreshProcessingMigrationControls();
                }
                return;
            }
            processingMigrationCancellation = null;
            processingMigrationBusy = false;
            if (outcome.Migrated)
            {
                settings = candidate!.Settings.Restore();
                host.ResetAITask();
                host.RefreshControls();
                host.Schedule();
            }
            processingMigrationReceipt = outcome.Receipt;
            host.RefreshControls();
        }
        catch (AdjustmentOperationExpiredException)
        {
            if (processingMigrationCancellation == cancellation)
            {
                processingMigrationCancellation = null;
                processingMigrationBusy = false;
                host.RefreshProcessingMigrationControls();
            }
        }
        catch (Exception error)
        {
            if (processingMigrationCancellation == cancellation)
            {
                processingMigrationCancellation = null;
                processingMigrationBusy = false;
                host.Report(error);
                host.RefreshProcessingMigrationControls();
            }
        }
    }

    internal void FailProcessingMigration(string path, long opened, long revision, CancellationTokenSource cancellation, Exception error, MigrationHost host)
    {
        if (processingMigrationCancellation != cancellation) return;
        processingMigrationCancellation = null;
        processingMigrationBusy = false;
        processingMigrationPending = null;
        if (!Closing && file == path && OpenRevision == opened && EditRevision == revision)
            host.Report(error);
        host.RefreshProcessingMigrationControls();
    }

    internal void TryFinishPendingProcessingMigration(MigrationHost host)
    {
        if (processingMigrationPending is not { } pending || !host.HasPreviewResult() || !exactReady) return;
        processingMigrationPending = null;
        FinishProcessingMigration(pending.Path, pending.Source, pending.Before, pending.ExpectedSettings, pending.ExpectedLook,
            pending.LookIdentity, pending.Opened, pending.Revision, pending.Result, pending.Cancellation, host);
    }

    internal void IsolatePaths(AppPaths isolatedPaths, UsageAnalytics isolatedAnalytics, string? editDirectory = null)
    {
        appPaths = isolatedPaths;
        usageAnalytics = isolatedAnalytics;
        persistence.RebindStore(new EditStore(editDirectory ?? isolatedPaths.EditsDirectory));
        batchJournal = new BatchJournal(isolatedPaths.BatchDirectory);
        diagnosticSession = new DiagnosticSessionStore(isolatedPaths.DiagnosticsDirectory);
        exportPreferenceStore = new ExportPreferenceStore(isolatedPaths.ExportPreferencesPath);
        var privacyPreferences = exportPreferenceStore.Read();
        exportIncludeLocation = privacyPreferences.IncludeLocation;
        exportIncludeSerialNumbers = privacyPreferences.IncludeSerialNumbers;
        InitCaptureSharpeningPreferences(isolatedPaths);
    }

    public void Dispose()
    {
        externalStoreWatcher?.Dispose();
        externalStoreWatcher = null;
        processingMigrationCancellation?.Cancel();
        processingMigrationCancellation?.Dispose();
        processingMigrationCancellation = null;
        processingMigrationPending = null;
        processingMigrationBusy = false;
    }
}
