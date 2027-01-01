namespace RawLab.Windows;

internal sealed record PhotoContentChangedDecision(bool AdoptPrevious, bool ApplyToRemaining);

internal sealed partial class EditorDocumentController
{
    private StoreRecoveryNotice? activeStoreRecoveryNotice;

    internal Func<string, PhotoContentChangedDecision?>? ConfirmContentChangedDecision { get; set; }
    internal Func<int, IReadOnlyList<string>, bool?>? ConfirmBatchContentChangedDecision { get; set; }
    internal StoreRecoveryNotice? ActiveStoreRecoveryNotice
    {
        get => activeStoreRecoveryNotice;
        set => activeStoreRecoveryNotice = value;
    }

    private static bool TryResolveOpenPhotoEditState(
        EditStore activeStore,
        string input,
        Func<string, PhotoContentChangedDecision?>? confirmContentChanged,
        PhotoIdentityResolution? preResolved,
        out PhotoEditState resolvedState)
    {
        var resolution = preResolved ?? activeStore.InspectPhotoIdentity(input, allowCloudDownload: true);
        if (!resolution.NeedsDecision)
        {
            resolvedState = resolution.State;
            return true;
        }
        var decision = confirmContentChanged?.Invoke(input);
        if (decision == null)
        {
            // 未做选择（窗口不可见或关掉对话框）：按没有调整打开，旧记录不动，下次再问。
            resolvedState = new PhotoEditState(resolution.State.Identity, null);
            return false;
        }
        if (decision.ApplyToRemaining)
            activeStore.SetSessionContentChangedDecision(decision.AdoptPrevious);
        resolvedState = activeStore.ApplyContentChangedDecision(
            input,
            string.IsNullOrEmpty(resolution.CurrentFingerprint) ? null : resolution.CurrentFingerprint,
            decision.AdoptPrevious);
        return true;
    }

    private (PhotoEditState Record, bool HasSavedEdit) ApplyRestoredEditsCore(
        string input,
        LookLibrary? lookLibrary,
        Func<string, Exception, bool> confirmReset,
        Func<string, PhotoContentChangedDecision?>? confirmContentChanged,
        PhotoIdentityResolution? preResolved,
        Exception? preResolvedError)
    {
        var consumedPreResolved = false;
        var openRepair = TransferSession.RepairLegacyNormalX3fOnOpen(
            input,
            path =>
            {
                var usePre = !consumedPreResolved;
                consumedPreResolved = true;
                return LoadEditsForOpen(path, confirmReset, confirmContentChanged,
                    usePre ? preResolved : null, usePre ? preResolvedError : null);
            });
        if (openRepair.WriteError is { } writeError)
        {
            diagnosticSession.RecordError("editPersistence", "repairLegacyNormalX3fOnOpen", writeError);
            System.Diagnostics.Trace.TraceWarning(
                "RawLab edit store failed to persist auto-repaired legacy normal X3F record ({0}: {1})",
                writeError.GetType().Name,
                DiagnosticSessionStore.CleanText(writeError.Message));
        }
        var (nextRecord, nextSettings, _) = openRepair;
        // 重新打开照片时对齐账本，避免与外部改动或刚接回的编辑失配；记录未变时不冲掉撤销历史。
        TransferSession.AlignReopenedRecord(nextRecord);
        var saved = nextRecord.Edit;
        var activeStore = persistence.EnsureStore();
        persistence.ApplyRestoredOpenState(input, nextRecord);
        processingMigrationReceipt = activeStore.ReadProcessingMigration(input);
        editGesture = null;
        openBaselineCaptureSharpening = ResolveOpenBaselineCaptureSharpening(input, saved, nextSettings, captureSharpeningDefaults.ToNewRawSettings());
        settings = nextSettings;
        lut = saved == null ? null : ResolveLook(saved, lookLibrary);
        return (nextRecord, saved != null);
    }

    internal void StopActiveStoreMaintenance()
    {
        if (persistence.Store is { } store)
        {
            store.StopPhotoIdentityBackfill();
            store.WaitForPendingBackup();
        }
    }
}
