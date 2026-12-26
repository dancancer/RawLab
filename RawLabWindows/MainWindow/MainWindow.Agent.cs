using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Media.Imaging;
using Microsoft.Win32;
using RawLab.Windows.Agent;

namespace RawLab.Windows;

public partial class MainWindow : IAgentWindowRpcHandler
{
    private DarkroomAgentSettingsStore? agentSettingsStore;
    private AgentSessionController? agentController;
    private AgentIpcServer? agentIpcServer;
    private bool assistantSidebarVisible;
    private DarkroomAgentRunResult? lastAssistantResult;
    private Guid? lastAssistantTransactionId;
    private string? lastAssistantError;
    private string? lastAssistantNotice;
    private readonly List<DarkroomStepTrace> assistantTraces = [];
    private readonly DarkroomProposalResolutionCache proposalResolutionCache = new();

    internal DarkroomAgentSettingsStore AgentSettingsStore => agentSettingsStore!;
    internal AgentSessionController AgentController => agentController!;
    internal AgentIpcServer? AgentIpcServerInstance => agentIpcServer;
    internal bool IsAgentTakeoverLocked => agentController?.IsTakeoverLocked == true;
    internal bool IsAssistantSidebarVisible => assistantSidebarVisible;
    internal IReadOnlyList<DarkroomStepTrace> AssistantTracesForTests => assistantTraces;
    internal string? LastAssistantErrorForTests => lastAssistantError;
    internal string? LastAssistantNoticeForTests => lastAssistantNotice;
    internal bool DocumentReadyForTests => documentController.Ready;
    internal bool HasPreviewResultForTests => previewController.Result != null;
    internal Adjustments CurrentSettingsForTests => documentController.Settings;
    internal string? CurrentLutForTests => documentController.Lut;

    string? IAgentWindowRpcHandler.CurrentPhotoPath => documentController.File;

    private void InitializeAgentSubsystem(AppPaths appPaths, string? agentIpcDirOverride = null, bool startIpcServer = true)
    {
        var agentStorageDir = Path.Combine(appPaths.Root, "Agent");
        agentSettingsStore = new DarkroomAgentSettingsStore(agentStorageDir);
        agentController = new AgentSessionController(agentSettingsStore);
        agentController.StateChanged += OnAgentControllerStateChanged;
        agentController.TakeoverConfirmationRequested += OnAgentTakeoverConfirmationRequested;
        agentController.CloudUploadConsentRequested += OnAgentCloudConsentRequested;

        if (AgentTakeoverBanner != null)
        {
            AgentTakeoverBanner.StopRequested += () => StopAgentTakeoverRequested();
        }
        if (RecentAgentEditBanner != null)
        {
            RecentAgentEditBanner.RestoreRequested += () => RestoreBeforeAgentEdit();
            RecentAgentEditBanner.DismissRequested += () => agentController.SetRecentAgentEditBanner(null);
        }
        if (DarkroomAssistantHost != null)
        {
            DarkroomAssistantHost.CloseRequested += () => SetAssistantSidebarVisible(false);
            DarkroomAssistantHost.RunRequested += (goal, zeroWrite) => _ = RunDarkroomAssistantAsync(goal, zeroWrite);
            DarkroomAssistantHost.StopRequested += () => StopAgentTakeoverRequested();
            DarkroomAssistantHost.ZeroWriteModeChanged += zeroWrite => agentSettingsStore.ZeroWritePreviewDefault = zeroWrite;
            DarkroomAssistantHost.PickAnchorToggled += active =>
            {
                if (canvasController.Inspection.PinModeEnabled != active)
                    InspectionPinModeClicked(this, new RoutedEventArgs());
            };
            DarkroomAssistantHost.AnchorChipClicked += anchorId =>
            {
                SelectInspectionAnchorFromScopes(anchorId);
                RefreshAssistantPanel();
            };
            DarkroomAssistantHost.ApplyZeroWriteProposalRequested += ApplyZeroWriteProposal;
            DarkroomAssistantHost.DiscardZeroWritePreviewRequested += DiscardZeroWritePreview;
            DarkroomAssistantHost.SaveProposalAsPresetRequested += SaveAssistantProposalAsPreset;
            DarkroomAssistantHost.UndoAssistantEditRequested += UndoLastAssistantEdit;
            DarkroomAssistantHost.SkillProfileSelected += profile =>
            {
                agentSettingsStore.SkillProfile = profile;
                RefreshAssistantPanel();
            };
            DarkroomAssistantHost.AttachCustomSkillRequested += () =>
            {
                var dlg = new OpenFileDialog
                {
                    Filter = "Markdown (*.md;*.markdown)|*.md;*.markdown|Text (*.txt)|*.txt|All (*.*)|*.*",
                    Title = Loc.Text("自定义技能文件")
                };
                if (dlg.ShowDialog(this) == true && !string.IsNullOrWhiteSpace(dlg.FileName))
                {
                    agentSettingsStore.CustomSkillPath = dlg.FileName;
                    RefreshAssistantPanel();
                }
            };
            DarkroomAssistantHost.ClearCustomSkillRequested += () =>
            {
                agentSettingsStore.CustomSkillPath = "";
                RefreshAssistantPanel();
            };
        }

        if (startIpcServer)
        {
            var resolvedIpcDir = agentIpcDirOverride;
            if (string.IsNullOrWhiteSpace(resolvedIpcDir) &&
                !StringComparer.OrdinalIgnoreCase.Equals(Path.GetFullPath(appPaths.Root), Path.GetFullPath(AppPaths.Default.Root)))
            {
                resolvedIpcDir = Path.Combine(appPaths.Root, "AgentIpc");
            }
            agentIpcServer = new AgentIpcServer(
                agentController,
                this,
                discoveryDirectoryOverride: resolvedIpcDir,
                claimActiveWindowFile: string.IsNullOrWhiteSpace(resolvedIpcDir) || string.Equals(appPaths.Root, AppPaths.Default.Root, StringComparison.OrdinalIgnoreCase));
            try { agentIpcServer.Start(); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.Security.SecurityException) { }
        }
        RefreshAgentUiState();
    }

    private void ShutdownAgentSubsystem()
    {
        try { agentController?.StopActiveTakeover(); } catch { }
        try { agentIpcServer?.Dispose(); } catch { }
    }

    private void OnAgentControllerStateChanged()
    {
        if (documentController.Closing || Dispatcher.HasShutdownStarted) return;
        if (Dispatcher.CheckAccess())
            RefreshAgentUiState();
        else
            Dispatcher.BeginInvoke(RefreshAgentUiState);
    }

    private void OnAgentTakeoverConfirmationRequested(PendingTakeoverConfirmation prompt)
    {
        if (documentController.Closing || Dispatcher.HasShutdownStarted)
        {
            agentController?.ResolveTakeoverConfirmation(false);
            return;
        }
        Dispatcher.BeginInvoke(() =>
        {
            if (documentController.Closing)
            {
                agentController?.ResolveTakeoverConfirmation(false);
                return;
            }
            var modal = new AgentTakeoverConfirmationWindow(prompt)
            {
                Owner = IsVisible ? this : null
            };
            var result = modal.ShowDialog() == true && modal.Allowed;
            agentController?.ResolveTakeoverConfirmation(result);
        });
    }

    private void OnAgentCloudConsentRequested(PendingCloudUploadConsent prompt)
    {
        if (documentController.Closing || Dispatcher.HasShutdownStarted)
        {
            agentController?.ResolveCloudUploadConsent(false);
            return;
        }
        Dispatcher.BeginInvoke(() =>
        {
            if (documentController.Closing)
            {
                agentController?.ResolveCloudUploadConsent(false);
                return;
            }
            var modal = new AgentCloudUploadConsentWindow(prompt)
            {
                Owner = IsVisible ? this : null
            };
            var granted = modal.ShowDialog() == true && modal.Allowed;
            agentController?.ResolveCloudUploadConsent(granted);
        });
    }

    internal void RefreshAgentUiState()
    {
        if (agentController == null) return;
        AgentTakeoverBanner?.RefreshTexts();
        AgentTakeoverBanner?.UpdateState(agentController);
        RecentAgentEditBanner?.RefreshTexts();
        RecentAgentEditBanner?.UpdateState(agentController.RecentAgentEditBanner, agentController.IsTakeoverActive);
        if (MenuStopAgentTakeover != null)
            MenuStopAgentTakeover.Visibility = agentController.IsTakeoverActive ? Visibility.Visible : Visibility.Collapsed;
        RefreshAssistantPanel();
        if (documentController.Ready && !documentController.Syncing)
        {
            RefreshControls();
        }
        else
        {
            RefreshWorkspaceAvailability();
        }
    }

    internal void RefreshAssistantPanel()
    {
        if (DarkroomAssistantHost == null || agentSettingsStore == null || agentController == null) return;
        var hasPhoto = documentController.File != null;
        var anchors = BuildCurrentScopeAnchorDisplay();
        var isLockedByExternal = agentController.ActiveExternalSessionId != null;
        var proposalMasksSkipped = lastAssistantResult is { Succeeded: true, ZeroWritePreview: true } activeProposal &&
            DarkroomAgentOrchestrator.ResolveProposal(
                activeProposal, documentController.Settings, documentController.Lut, inspectorController.Films, proposalResolutionCache).SkippedMasks;
        DarkroomAssistantHost.RefreshTexts();
        DarkroomAssistantHost.UpdateState(
            agentSettingsStore,
            hasPhoto,
            agentController.IsNativeAssistantRunning,
            isLockedByExternal,
            canvasController.Inspection.PinModeEnabled,
            anchors,
            assistantTraces,
            lastAssistantResult,
            lastAssistantTransactionId != null,
            lastAssistantError,
            lastAssistantNotice,
            proposalMasksSkipped);
    }

    private IReadOnlyList<ScopeAnchorDisplayInfo> BuildCurrentScopeAnchorDisplay()
    {
        var inspection = canvasController.Inspection;
        var list = new List<ScopeAnchorDisplayInfo>(inspection.Anchors.Count);
        var img = previewController.Result?.Image;
        for (var i = 0; i < inspection.Anchors.Count; i++)
        {
            var anchor = inspection.Anchors[i];
            var probe = scopesSnapshot != null && i < scopesSnapshot.Anchors.Count ? scopesSnapshot.Anchors[i] : null;
            float r = probe?.R ?? 0f;
            float g = probe?.G ?? 0f;
            float b = probe?.B ?? 0f;
            float luma = probe?.Luma ?? 0f;
            if (probe == null && img != null && InspectionDisplayPoint(anchor) is { } pt &&
                InspectionOverlayRenderer.SampleBitmap(img, pt.X, pt.Y) is { } sampled)
            {
                r = sampled.R / 255f;
                g = sampled.G / 255f;
                b = sampled.B / 255f;
                luma = (float)sampled.Luminance;
            }
            list.Add(new ScopeAnchorDisplayInfo(
                anchor.Id,
                i + 1,
                r,
                g,
                b,
                luma,
                inspection.SelectedAnchorId == anchor.Id));
        }
        return list;
    }

    internal void SetAssistantSidebarVisible(bool visible)
    {
        assistantSidebarVisible = visible;
        if (DarkroomAssistantHost != null)
            DarkroomAssistantHost.Visibility = visible ? Visibility.Visible : Visibility.Collapsed;
        if (AssistantSplitter != null)
            AssistantSplitter.Visibility = visible ? Visibility.Visible : Visibility.Collapsed;
        if (AssistantColumn != null)
        {
            AssistantColumn.MinWidth = visible ? 260 : 0;
            AssistantColumn.Width = new GridLength(visible ? 296 : 0);
        }
        if (AssistantSplitterColumn != null)
            AssistantSplitterColumn.Width = new GridLength(visible ? 5 : 0);
        if (AssistantToggleButton != null)
            AssistantToggleButton.Tag = visible ? "selected" : null;
        if (MenuAssistant != null)
            MenuAssistant.IsChecked = visible;
        RefreshAssistantPanel();
    }

    private void AssistantToggleClicked(object sender, RoutedEventArgs e) =>
        SetAssistantSidebarVisible(!assistantSidebarVisible);

    private void StopAgentTakeoverRequested()
    {
        agentController?.StopActiveTakeover();
        if (agentController?.IsAssistantPreviewActive == true)
        {
            agentController.ClearAssistantZeroWritePreview();
            Schedule();
        }
        SetStatus(() => Loc.Text("已停止外部/助手接管。"));
    }

    private void StopAgentTakeoverClicked(object sender, RoutedEventArgs e) => StopAgentTakeoverRequested();

    internal async Task<DarkroomAgentRunResult?> RunDarkroomAssistantAsync(
        string userGoal,
        bool zeroWritePreview,
        IAgentVlmClient? vlmOverride = null)
    {
        if (agentController == null || agentSettingsStore == null) return null;
        if (documentController.File == null)
        {
            lastAssistantError = Loc.Text("载入照片后可用");
            RefreshAssistantPanel();
            return null;
        }
        if (agentController.IsTakeoverActive)
        {
            lastAssistantError = Loc.Text("当前已有接管会话正在运行。");
            RefreshAssistantPanel();
            return null;
        }

        var sessionId = "assistant-" + Guid.NewGuid().ToString("N")[..10];
        lastAssistantError = null;
        lastAssistantNotice = null;
        assistantTraces.Clear();
        lastAssistantResult = null;

        try
        {
            agentController.BeginNativeAssistantSession(sessionId, "Darkroom Assistant");
            var ct = agentController.BeginOrGetOperationToken();
            var vlm = vlmOverride ?? new HttpAgentVlmClient();
            var adapter = new MainWindowDarkroomEnvironmentAdapter(this, sessionId);
            var orchestrator = new DarkroomAgentOrchestrator(vlm, adapter);
            var anchors = BuildAgentAnchorsFromInspection();

            var result = await orchestrator.RunAsync(
                userGoal,
                agentSettingsStore.VlmConfig,
                agentSettingsStore.GetApiKey(),
                zeroWritePreview,
                anchors,
                requestCloudUploadConsentAsync: () => agentController.RequestCloudUploadConsentIfNeededAsync(),
                confirmLargeJumpAsync: jump => Task.FromResult(ConfirmLargeJumpOnUi(jump)),
                onStepCompleted: trace => Dispatcher.BeginInvoke(() =>
                {
                    assistantTraces.Add(trace);
                    agentController.RecordStep(sessionId, trace.Reasoning, "assistant.step", trace.AppliedChanges.Keys.ToList());
                    RefreshAssistantPanel();
                }),
                skillProfile: agentSettingsStore.SkillProfile,
                customSkillMarkdown: agentSettingsStore.LoadActiveCustomSkillMarkdown(),
                cancellationToken: ct);

            lastAssistantResult = result;
            if (!result.Succeeded && !result.CancelledByUser)
            {
                lastAssistantError = result.FailureReason;
            }
            if (result.Succeeded && result.ZeroWritePreview)
            {
                proposalResolutionCache.Clear();
                var resolved = DarkroomAgentOrchestrator.ResolveProposal(
                    result, documentController.Settings, documentController.Lut, inspectorController.Films, proposalResolutionCache);
                agentController.SetAssistantZeroWritePreview(resolved.PreviewSettings, resolved.PreviewFilmId);
                Schedule();
            }
            else if (result.Succeeded)
            {
                ShowAssistantOutcome(result, result.NetDiff, adapter.CommitOutcome, result.MasksSkippedBecauseChanged);
            }
            return lastAssistantResult;
        }
        catch (AgentVlmClientException vlmErr)
        {
            lastAssistantError = vlmErr.Message;
            return null;
        }
        catch (Exception err)
        {
            lastAssistantError = AgentSecretRedactor.Redact(err.Message, agentSettingsStore.GetApiKey());
            return null;
        }
        finally
        {
            agentController.EndNativeAssistantSession();
            RefreshAgentUiState();
        }
    }

    private bool ConfirmLargeJumpOnUi(AgentJumpCheckResult jump)
    {
        bool Ask() => MessageBox.Show(
            this,
            Loc.Format("本次参数调整幅度较大（{0}），是否继续应用？", string.Join(", ", jump.Reasons)),
            Loc.Text("暗房助手"),
            MessageBoxButton.YesNo,
            MessageBoxImage.Warning,
            MessageBoxResult.No) == MessageBoxResult.Yes;

        return Dispatcher.CheckAccess() ? Ask() : Dispatcher.Invoke(Ask);
    }

    internal Adjustments? ResolveActiveAssistantPreviewSettings()
    {
        if (agentController?.IsAssistantPreviewActive != true) return null;
        if (lastAssistantResult is { Succeeded: true, ZeroWritePreview: true } proposal)
        {
            return DarkroomAgentOrchestrator.ResolveProposal(
                proposal, documentController.Settings, documentController.Lut, inspectorController.Films, proposalResolutionCache).PreviewSettings;
        }
        return agentController.AssistantPreviewSettings;
    }

    internal string? ResolveActiveAssistantPreviewLut()
    {
        if (agentController?.IsAssistantPreviewActive != true) return null;
        if (lastAssistantResult is { Succeeded: true, ZeroWritePreview: true } proposal)
        {
            return DarkroomAgentOrchestrator.ResolveProposal(
                proposal, documentController.Settings, documentController.Lut, inspectorController.Films, proposalResolutionCache).PreviewFilmId;
        }
        return agentController.AssistantPreviewLut;
    }

    internal void ApplyZeroWriteProposal()
    {
        if (lastAssistantResult is not { Succeeded: true, ZeroWritePreview: true } proposal ||
            documentController.File == null || agentController == null)
        {
            return;
        }

        var resolved = DarkroomAgentOrchestrator.ResolveProposal(
            proposal, documentController.Settings, documentController.Lut, inspectorController.Films, proposalResolutionCache);
        if (resolved.DiffChanges.Count == 0)
        {
            agentController.ClearAssistantZeroWritePreview();
            if (resolved.SkippedMasks)
            {
                ShowAssistantOutcome(proposal, resolved.DiffChanges, null, masksSkipped: true);
                Schedule();
                RefreshAgentUiState();
            }
            else
            {
                DiscardZeroWritePreview();
            }
            return;
        }

        var sessionId = "assistant-apply-" + Guid.NewGuid().ToString("N")[..8];
        var res = ApplyAgentMutation(
            sessionId,
            resolved.DiffChanges,
            mode: "diff",
            units: "ui",
            confirmLargeJump: true,
            sourceKind: AgentSessionSourceKind.Assistant,
            sourceNote: "Darkroom Assistant Proposal",
            disambiguateDiffTargets: false);

        agentController.ClearAssistantZeroWritePreview();
        ShowAssistantOutcome(proposal, resolved.DiffChanges, res, resolved.SkippedMasks);
        if (res.TransactionId == null) Schedule(); // 什么都没写入时没有别处重绘，画面会停在试看效果上
        RefreshAgentUiState();
    }

    // 面板只列真正写入的修改：蒙版部分被拒时说明原因，什么都没写入时不显示“已应用”。
    private void ShowAssistantOutcome(
        DarkroomAgentRunResult result,
        IReadOnlyDictionary<string, object?> requested,
        AgentMutationOutcome? outcome,
        bool masksSkipped)
    {
        var applied = requested
            .Where(kv => outcome?.AppliedFields.Contains(AgentV25ParameterMapper.ResolveCanonicalKey(kv.Key)) == true)
            .ToDictionary(kv => kv.Key, kv => kv.Value, StringComparer.Ordinal);
        string? notice = outcome?.MaskResolution?.UiRefusal;
        if (masksSkipped)
        {
            notice = applied.Count > 0
                ? Loc.Text("蒙版在生成建议后已被修改，已应用其他调整并保留当前蒙版。")
                : Loc.Text("蒙版在生成建议后已被修改，已保留当前蒙版。");
        }
        else if (notice == null && applied.Count == 0)
        {
            notice = Loc.Text("未产生参数变化");
        }
        lastAssistantNotice = notice;
        if (notice != null) SetStatus(() => notice);
        lastAssistantTransactionId = outcome?.TransactionId;
        lastAssistantResult = result with
        {
            ZeroWritePreview = false,
            NetDiff = applied,
            FinalSettings = documentController.Settings.Capture().Restore(),
            MasksSkippedBecauseChanged = masksSkipped
        };
    }

    internal void DiscardZeroWritePreview()
    {
        proposalResolutionCache.Clear();
        agentController?.ClearAssistantZeroWritePreview();
        lastAssistantResult = null;
        assistantTraces.Clear();
        lastAssistantError = null;
        lastAssistantNotice = null;
        Schedule();
        RefreshAgentUiState();
    }

    internal void SaveAssistantProposalAsPreset()
    {
        if (documentController.File == null) return;
        var sourceSettings = ResolveActiveAssistantPreviewSettings()
            ?? lastAssistantResult?.FinalSettings ?? documentController.Settings;
        var sourceLut = agentController?.IsAssistantPreviewActive == true
            ? ResolveActiveAssistantPreviewLut()
            : lastAssistantResult?.FinalFilmId ?? documentController.Lut;

        var identity = CurrentOrReadViewSource();
        var lookId = sourceSettings.HasLook ? null : inspectorController.LookLibrary?.IdentityForPath(sourceLut) ?? sourceLut;
        var savedEdit = new SavedEdit(identity, sourceSettings.Capture(), lookId);
        var payload = TransferSession.Copy(AdjustmentScope.All, savedEdit, CurrentTransferContext());
        var existing = inspectorController.PresetStore.List();
        var baseName = Loc.Text("暗房助手预设");
        var name = baseName;
        var n = 2;
        while (existing.Any(p => string.Equals(p.Name, name, StringComparison.OrdinalIgnoreCase)))
            name = $"{baseName} ({n++})";

        inspectorController.PresetStore.Create(name, payload);
        RefreshQuickPresets();
        SetStatus(() => Loc.Format("已保存预设“{0}”。", name));
    }

    internal void UndoLastAssistantEdit()
    {
        if (documentController.File == null || lastAssistantTransactionId is not { } txId) return;
        var outcomes = TransferSession.UndoPhoto(documentController.File, txId, HistoryTargetIsCurrent);
        AdoptAdjustmentOutcomes(outcomes, new Dictionary<string, Exception?>(StringComparer.OrdinalIgnoreCase));
        if (outcomes.Any(o => o.Status == AdjustmentStatus.Applied))
        {
            lastAssistantTransactionId = null;
            agentController?.SetRecentAgentEditBanner(null);
            SetStatus(() => Loc.Text("已单步撤销"));
        }
        RefreshAgentUiState();
    }

    internal void RestoreBeforeAgentEdit()
    {
        if (IsAgentTakeoverLocked || agentController?.RecentAgentEditBanner is not { } banner) return;
        if (documentController.File == null ||
            !StringComparer.OrdinalIgnoreCase.Equals(Path.GetFullPath(documentController.File), Path.GetFullPath(banner.PhotoPath)))
        {
            return;
        }
        try
        {
            var store = documentController.Persistence.EnsureStore();
            if (store.GetSnapshot(banner.SnapshotId) is not { } entry) return;
            var targetEdit = entry.DecodeSavedEdit(CurrentOrReadViewSource());
            var before = documentController.CurrentEditRecord ?? new PhotoEditState(targetEdit.Identity, null);
            var outcome = TransferSession.ApplySnapshotOperation(before, targetEdit, entry.Name);
            if (outcome.Saved != null) AdoptSavedEdit(outcome.Saved);
            agentController.SetRecentAgentEditBanner(null);
            SetStatus(() => Loc.Text("已恢复到接管前基线。"));
        }
        catch (Exception err)
        {
            Report(err);
        }
    }

    internal sealed record AgentMutationOutcome(
        EditSnapshotEntry? BaselineSnapshot,
        Guid? TransactionId,
        IReadOnlyList<string> AppliedFields,
        IReadOnlyList<string> ClampedFields,
        Dictionary<string, object?> StateUi,
        AgentMaskEditResolution? MaskResolution = null);

    internal AgentMutationOutcome ApplyAgentMutation(
        string sessionId,
        IReadOnlyDictionary<string, object?> changes,
        string mode,
        string units,
        bool confirmLargeJump,
        AgentSessionSourceKind sourceKind,
        string sourceNote,
        long? sourceTimestampMs = null,
        string? undoGroupLabel = null,
        bool disambiguateDiffTargets = true)
    {
        if (documentController.File is not { } file)
            throw new AgentRpcException(AgentIpcErrorCode.PhotoNotOpen, "No photo is currently open.");
        if (documentController.Exporting || documentController.Closing || workspaceController.AiJob.State.IsRunning || canvasController.Transform.Active)
            throw new AgentRpcException(AgentIpcErrorCode.Busy, "Editor is currently busy or in geometry draft.");

        var provenance = new EditProvenance(
            sourceKind.ToEditSourceKind(),
            sourceNote ?? "",
            sourceTimestampMs ?? DateTimeOffset.UtcNow.ToUnixTimeMilliseconds());
        provenance.Validate();

        var maskRes = AgentV25ParameterMapper.ResolveMaskEdit(
            changes, documentController.Settings.LocalMasks, documentController.Settings.IsHDREditing);
        var isRaw = !LibraryEntry.IsRaster(file);
        var currentUi = AgentV25ParameterMapper.SnapshotUIState(documentController.Settings, documentController.Lut, isRaw);
        var clampReport = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(
            maskRes.Changes,
            mode,
            currentUi,
            documentController.Settings.IsHDREditing,
            allowLocalMasks: false,
            storedMasks: documentController.Settings.LocalMasks);

        if (!string.Equals(units, "protocol", StringComparison.OrdinalIgnoreCase))
        {
            var jump = AgentV25ParameterMapper.CheckLargeJump(clampReport.SanitizedChanges, mode, documentController.Settings);
            if (jump.RequiresConfirmation && !confirmLargeJump)
            {
                throw new AgentRpcException(
                    AgentIpcErrorCode.JumpConfirmationRequired,
                    "Adjustment exceeds large-jump guardrail.",
                    new Dictionary<string, object?>
                    {
                        ["reasons"] = jump.Reasons,
                        ["exposure_delta_ev"] = jump.ExposureDeltaEv,
                        ["shadows_delta_ui"] = jump.ShadowsDeltaUi
                    });
            }
        }

        if (documentController.Interacting) documentController.Interacting = false;
        _ = SaveEdits();

        var store = documentController.Persistence.EnsureStore();
        var identity = CurrentOrReadViewSource();
        var expected = documentController.CurrentEditRecord ?? store.ReadState(identity);

        var nextSettings = documentController.Settings.Capture().Restore();
        if (documentController.Settings.AsShot is { } wb)
            nextSettings.ResolveWhiteBalance(wb);
        var nextFilmPath = documentController.Lut;
        var appliedFields = AgentV25ParameterMapper.ApplyChanges(
            maskRes.Changes,
            nextSettings,
            ref nextFilmPath,
            inspectorController.Films,
            mode,
            units,
            disambiguateDiffTargets: disambiguateDiffTargets,
            preResolvedMasks: !maskRes.IsRefused && maskRes.HasChanges ? maskRes.Stack : null);

        var beforeLookKey = documentController.Settings.HasLook ? null : inspectorController.LookLibrary?.IdentityForPath(documentController.Lut) ?? documentController.Lut;
        var beforeEdit = new SavedEdit(identity, documentController.Settings.Capture(), beforeLookKey);
        var nextLookKey = nextSettings.HasLook ? null : inspectorController.LookLibrary?.IdentityForPath(nextFilmPath) ?? nextFilmPath;
        var targetEdit = new SavedEdit(identity, nextSettings.Capture(), nextLookKey);
        var label = string.IsNullOrWhiteSpace(undoGroupLabel) ? sourceNote ?? sourceKind.ToWireString() : undoGroupLabel!;
        IReadOnlyList<string> clampedFields = maskRes.IsRefused ? [.. clampReport.ClampedFields, "local.masks"] : clampReport.ClampedFields;

        // 零变化不建撤销步、也不建“接管前基准”快照。
        if (beforeEdit.SameAs(targetEdit))
        {
            if (maskRes.UiRefusal is { } refusalMsg)
            {
                SetStatus(() => refusalMsg);
                agentController?.RecordStep(sessionId, refusalMsg, "apply_edits", []);
            }
            var unchangedUi = AgentV25ParameterMapper.SnapshotUIState(documentController.Settings, documentController.Lut, isRaw);
            unchangedUi["local.masks"] = LocalMaskRasterParams.WithoutData(unchangedUi["local.masks"]);
            return new AgentMutationOutcome(agentController?.GetBaselineSnapshot(sessionId), null, [], clampedFields, unchangedUi, maskRes);
        }

        var baselineSnapshot = agentController?.GetBaselineSnapshot(sessionId);
        PreAgentAutoSnapshotOptions? baselineOptions = null;
        if (baselineSnapshot == null)
        {
            var baseName = Loc.Text("接管前基准");
            var opts = new PreAgentAutoSnapshotOptions(sessionId, baseName, CurrentSnapshotRendition);
            if (store.IsNativeSqliteBacked)
            {
                baselineSnapshot = store.EnsurePreAgentBaselineSnapshot(identity, opts, expected.Edit);
                agentController?.RecordBaselineSnapshot(sessionId, baselineSnapshot);
                baselineOptions = null;
            }
            else
            {
                baselineSnapshot = new EditSnapshotEntry("memory-baseline", file, CurrentSnapshotRendition, baseName, 23, "{}", 0, 0);
            }
        }

        var outcome = TransferSession.ApplySnapshotOperation(
            expected,
            targetEdit,
            label,
            preserveDormantHdr: true,
            isCurrent: null,
            provenance: provenance,
            autoSnapshot: baselineOptions);

        if (outcome.Status is not (AdjustmentStatus.Applied or AdjustmentStatus.Unchanged))
            throw new AgentRpcException(AgentIpcErrorCode.InternalError, outcome.Error?.Message ?? "Failed to apply agent mutation.");

        if (outcome.Saved != null) AdoptSavedEdit(outcome.Saved);
        if (maskRes.UiRefusal is { } partialRefusal)
            SetStatus(() => partialRefusal);
        agentController?.RecordStep(sessionId, maskRes.UiRefusal ?? label, "apply_edits", appliedFields);
        agentController?.SetRecentAgentEditBanner(new RecentAgentEditBannerState(
            file,
            baselineSnapshot.SnapshotId,
            $"{label} ({appliedFields.Count} fields)",
            DateTimeOffset.UtcNow));

        var updatedTxId = TransferSession.PhotoHistoryID(file, undo: true);
        var nextUi = AgentV25ParameterMapper.SnapshotUIState(documentController.Settings, documentController.Lut, isRaw);
        nextUi["local.masks"] = LocalMaskRasterParams.WithoutData(nextUi["local.masks"]);
        return new AgentMutationOutcome(baselineSnapshot, updatedTxId, appliedFields, clampedFields, nextUi, maskRes);
    }

    internal (byte[] ImageBytes, int Width, int Height, AgentScopesMetrics Scopes) RenderZeroWritePreviewAndScopes(
        Adjustments candidateSettings,
        string? candidateFilmId,
        int maxEdgePx,
        string format,
        IReadOnlyList<AgentRegionAnchor> anchors)
    {
        var (file, gpuMode, aiBackend) = Dispatcher.CheckAccess()
            ? (documentController.File, RequestedGpuMode, RequestedAIBackend)
            : Dispatcher.Invoke(() => (documentController.File, RequestedGpuMode, RequestedAIBackend));
        if (file is null)
            throw new AgentRpcException(AgentIpcErrorCode.PhotoNotOpen, "No photo is currently open.");

        var clampedEdge = Math.Clamp(maxEdgePx, 128, 2048);
        using var engine = previewController.CreateRenderEngine(
            documentController.Paths,
            ResolveAIModelDirectory(),
            workspaceController.AiDiagnostics,
            gpuMode,
            aiBackend,
            workspaceController.AiPreference.DeviceID);
        var rendered = engine.Render(
            file,
            candidateSettings,
            candidateFilmId,
            clampedEdge,
            interactive: false,
            output: null,
            statistics: true,
            clipping: false);

        if (rendered?.Image is not { } bitmap)
            throw new AgentRpcException(AgentIpcErrorCode.InternalError, "Offscreen preview render failed.");
        if (!bitmap.IsFrozen && bitmap.CanFreeze)
            bitmap.Freeze();

        var (bgra8, width, height, stride) = RenderEngine.ExtractBGRA8Preview(bitmap);
        var scopes = AgentBshAnalyzer.DiagnoseBgra8(bgra8, width, height, stride, rendered.Histogram, anchors);

        using var ms = new MemoryStream();
        BitmapEncoder encoder = string.Equals(format, "png", StringComparison.OrdinalIgnoreCase)
            ? new PngBitmapEncoder()
            : new JpegBitmapEncoder { QualityLevel = 88 };
        encoder.Frames.Add(BitmapFrame.Create(bitmap));
        encoder.Save(ms);
        return (ms.ToArray(), width, height, scopes);
    }

    private List<AgentRegionAnchor> BuildAgentAnchorsFromInspection()
    {
        var list = new List<AgentRegionAnchor>();
        var idx = 0;
        foreach (var anchor in canvasController.Inspection.Anchors)
        {
            idx++;
            if (InspectionDisplayPoint(anchor) is { } pt &&
                double.IsFinite(pt.X) && double.IsFinite(pt.Y))
            {
                list.Add(new AgentRegionAnchor($"anchor_{idx}", pt.X, pt.Y, "sample"));
            }
        }
        return list;
    }
}
