using System.IO;
using System.Text.Json;
using System.Windows;
using RawLab.Windows.Agent;

namespace RawLab.Windows;

public partial class MainWindow : IAgentWindowRpcHandler
{
    Dictionary<string, object?> IAgentWindowRpcHandler.HandleCapabilities()
    {
        agentController?.EnsureExternalTakeoverEnabled();
        var cap = AdjustmentFieldSpec.V25Capabilities;
        return new Dictionary<string, object?>
        {
            ["version"] = 1,
            ["protocol_version"] = cap.IpcProtocolVersion,
            ["ipc_protocol_version"] = cap.IpcProtocolVersion,
            ["recipe_schema_version"] = cap.RecipeSchemaVersion,
            ["platform"] = "windows",
            ["window_id"] = agentController?.WindowId ?? "",
            ["takeover_enabled"] = agentSettingsStore?.IpcTakeoverEnabled ?? true,
            ["is_takeover_active"] = IsAgentTakeoverLocked,
            ["has_open_photo"] = documentController.File != null,
            ["photo_path"] = documentController.File,
            ["total_parameters"] = cap.TotalParameters,
            ["transferable_parameters"] = cap.TransferableParameters,
            ["local_only_parameters"] = cap.LocalOnlyParameters,
            ["groups"] = cap.Groups,
            ["supported_modes"] = cap.SupportedModes,
            ["provenance_sources"] = cap.ProvenanceSources,
            ["supports_local_masks"] = true,
            ["v25_parameter_count"] = AdjustmentFieldSpec.V25ParameterList.Count,
            ["parameters"] = cap.ById,
            ["guardrails"] = new Dictionary<string, object?>
            {
                ["clamp_non_finite"] = true,
                ["jump_confirm_exposure_ev"] = AgentV25ParameterMapper.MaxLargeJumpExposureEv,
                ["jump_confirm_shadows"] = AgentV25ParameterMapper.MaxLargeJumpShadowsUi
            },
            ["transports"] = new[] { "named_pipe" },
            ["methods"] = new[]
            {
                "capabilities", "auth.authenticate", "get_state", "apply_edits",
                "render_preview", "get_scopes", "snapshot", "undo", "release", "end_session", "stop"
            }
        };
    }

    Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleGetStateAsync(CancellationToken ct) =>
        Dispatcher.InvokeAsync(() =>
        {
            agentController!.EnsureExternalTakeoverEnabled();
            if (agentController.ActiveExternalSessionId is { } activeSid && agentController.IsSessionRevoked(activeSid))
            {
                throw new AgentRpcException(AgentIpcErrorCode.UserRevoked, "Agent session revoked.",
                    new Dictionary<string, object?> { ["reason"] = "user_revoked", ["window_id"] = agentController.WindowId });
            }
            if (documentController.File is not { } file)
                throw new AgentRpcException(AgentIpcErrorCode.PhotoNotOpen, "No photo is currently open.");
            var isRaw = !LibraryEntry.IsRaster(file);
            var provenance = documentController.Persistence.EnsureStore().ReadProvenance(file);
            var activeId = agentController.ActiveExternalSessionId;
            var baselineId = activeId != null ? agentController.GetBaselineSnapshot(activeId, file)?.SnapshotId : null;
            var state = AgentV25ParameterMapper.SnapshotState(
                documentController.Settings,
                documentController.Lut,
                file,
                agentController.WindowId,
                isRaw,
                processingVersion: documentController.Settings.Processing.Version,
                provenance: provenance,
                activeSessionId: activeId,
                baselineSnapshotId: baselineId,
                takeoverLocked: IsAgentTakeoverLocked);
            agentController.RecordRead(file, documentController.Settings.LocalMasks);
            return state;
        }, System.Windows.Threading.DispatcherPriority.Normal, ct).Task;

    async Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleApplyEditsAsync(JsonElement parameters, CancellationToken ct)
    {
        agentController!.EnsureExternalTakeoverEnabled();
        var explicitSid = parameters.TryGetProperty("session_id", out var sidEl) && sidEl.ValueKind == JsonValueKind.String
            ? sidEl.GetString()?.Trim()
            : null;
        var sessionId = !string.IsNullOrEmpty(explicitSid)
            ? explicitSid!
            : agentController.ActiveExternalSessionId ?? ("external-session-" + Guid.NewGuid().ToString("N")[..8]);
        agentController.ThrowIfRevoked(sessionId);
        var photo = await Dispatcher.InvokeAsync(() => RequireTargetPhoto(TargetPhoto(parameters) ?? agentController.LastReadPhoto, forEdit: true),
            System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);

        var sourceKindRaw = (string?)null;
        var sourceNote = (string?)null;
        long? sourceTimestampMs = null;
        if (parameters.TryGetProperty("provenance", out var provEl) && provEl.ValueKind == JsonValueKind.Object)
        {
            if (provEl.TryGetProperty("source_kind", out var pSkEl) && pSkEl.ValueKind == JsonValueKind.String)
                sourceKindRaw = pSkEl.GetString();
            if (provEl.TryGetProperty("source_note", out var pSnEl) && pSnEl.ValueKind == JsonValueKind.String)
                sourceNote = pSnEl.GetString();
            if (provEl.TryGetProperty("source_timestamp_ms", out var pTsEl) && pTsEl.ValueKind == JsonValueKind.Number && pTsEl.TryGetInt64(out var tsVal))
                sourceTimestampMs = tsVal;
        }
        if (string.IsNullOrEmpty(sourceKindRaw) && parameters.TryGetProperty("source_kind", out var topSkEl) && topSkEl.ValueKind == JsonValueKind.String)
            sourceKindRaw = topSkEl.GetString();
        if (string.IsNullOrEmpty(sourceNote) && parameters.TryGetProperty("source_note", out var topSnEl) && topSnEl.ValueKind == JsonValueKind.String)
            sourceNote = topSnEl.GetString();

        if (!string.IsNullOrEmpty(sourceKindRaw) &&
            sourceKindRaw is not ("agent_mcp" or "agent_cli" or "agent_assistant"))
        {
            throw new AgentRpcException(AgentIpcErrorCode.InvalidParams,
                $"Unsupported provenance.source_kind '{sourceKindRaw}'. Expected agent_mcp, agent_cli, or agent_assistant.");
        }
        var sourceKind = AgentSessionSourceKindExtensions.ParseOrDefault(sourceKindRaw);
        sourceNote ??= sourceKind.ToWireString();

        var mode = parameters.TryGetProperty("mode", out var mEl) && mEl.ValueKind == JsonValueKind.String
            ? mEl.GetString() ?? "diff"
            : "diff";
        var units = parameters.TryGetProperty("units", out var uEl) && uEl.ValueKind == JsonValueKind.String
            ? uEl.GetString() ?? "ui"
            : "ui";
        var confirmLargeJump = parameters.TryGetProperty("confirm_large_jump", out var jEl) && jEl.ValueKind == JsonValueKind.True;
        var undoLabel = parameters.TryGetProperty("undo_group_label", out var ulEl) && ulEl.ValueKind == JsonValueKind.String
            ? ulEl.GetString()
            : null;

        var changes = new Dictionary<string, object?>(StringComparer.Ordinal);
        if (parameters.TryGetProperty("changes", out var chEl) && chEl.ValueKind == JsonValueKind.Object)
        {
            foreach (var prop in chEl.EnumerateObject())
                changes[prop.Name] = prop.Value.Clone();
        }
        if (parameters.TryGetProperty("mask_stack", out var msEl)) AgentV25ParameterMapper.AddMaskStack(changes, msEl.Clone());

        var startedTakeover = agentController.ActiveExternalSessionId == null;
        var approval = await Dispatcher.InvokeAsync(() => BeginExternalEditAsync(sessionId, sourceKind, sourceNote, photo, ct),
            System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);
        AgentMutationOutcome outcome;
        try
        {
            await approval.ConfigureAwait(false);
            outcome = await Dispatcher.InvokeAsync(() =>
            {
                RequireReadyForExternalEdit(sessionId, photo, startedTakeover);
                AgentMutationOutcome applied;
                try
                {
                    applied = ApplyAgentMutation(
                        sessionId,
                        changes,
                        mode,
                        units,
                        confirmLargeJump,
                        sourceKind,
                        sourceNote,
                        sourceTimestampMs: sourceTimestampMs,
                        undoGroupLabel: undoLabel,
                        knownMasks: agentController.MasksLastRead(photo));
                }
                catch (AgentRpcException error) when (startedTakeover && error.Code == AgentIpcErrorCode.Busy)
                {
                    agentController.ReleaseTakeover(sessionId); // 要重新读了再来，不能让用户一直锁着等
                    throw;
                }
                agentController.RecordEdit(photo, applied.MasksBefore, documentController.Settings.LocalMasks, applied.TransactionId);
                return applied;
            }, System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);
        }
        // 用户自己拒绝的不用再告诉他，和 Mac、Linux 一样；没人回答的带着说明。
        catch (Exception error) when (error is not (OperationCanceledException or
            AgentRpcException { Code: AgentIpcErrorCode.UserRevoked, LocalizedUiMessage: null }))
        {
            await Dispatcher.InvokeAsync(() => ReportAgentEditFailure(sessionId, error));
            throw;
        }

        var reply = new Dictionary<string, object?>
        {
            ["ok"] = true,
            ["applied"] = true, // 请求已处理；照片有没有变看 applied_fields
            ["session_id"] = sessionId,
            ["baseline_snapshot_id"] = outcome.BaselineSnapshot?.SnapshotId,
            ["applied_fields"] = outcome.AppliedFields,
            ["clamped_fields"] = outcome.ClampedFields,
            ["provenance"] = new Dictionary<string, object?>
            {
                ["source_kind"] = sourceKind.ToWireString(),
                ["source_note"] = sourceNote,
                ["source_timestamp_ms"] = sourceTimestampMs
            },
            ["state_ui"] = outcome.StateUi
        };
        if (outcome.MaskResolution.ReplyObject is { } maskEditReply)
            reply["mask_edit"] = maskEditReply;
        return reply;
    }

    async Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleRenderPreviewAsync(JsonElement parameters, CancellationToken ct)
    {
        await Dispatcher.InvokeAsync(() => agentController!.EnsureExternalTakeoverEnabled(),
            System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);
        if (parameters.TryGetProperty("session_id", out var sidEl) && sidEl.ValueKind == JsonValueKind.String)
            agentController!.ThrowIfRevoked(sidEl.GetString()!);

        var maxEdge = parameters.TryGetProperty("max_edge_px", out var edgeEl) && edgeEl.TryGetInt32(out var edgeVal)
            ? edgeVal
            : parameters.TryGetProperty("max_edge", out var edgeLegacyEl) && edgeLegacyEl.TryGetInt32(out var edgeLegacyVal)
                ? edgeLegacyVal
                : 1024;
        var format = parameters.TryGetProperty("format", out var fmtEl) && fmtEl.ValueKind == JsonValueKind.String
            ? fmtEl.GetString() ?? "jpeg"
            : "jpeg";
        var topLevelUnits = parameters.TryGetProperty("units", out var topUnitsEl) && topUnitsEl.ValueKind == JsonValueKind.String
            ? topUnitsEl.GetString() ?? "ui"
            : "ui";

        var (candidateSettings, candidateLut, anchors, rendition) = await Dispatcher.InvokeAsync(() =>
        {
            RequireTargetPhoto(TargetPhoto(parameters));
            var cloned = documentController.Settings.Capture().Restore();
            if (documentController.Settings.AsShot is { } wb) cloned.ResolveWhiteBalance(wb);
            var lut = documentController.Lut;

            if (parameters.TryGetProperty("adjustments_override", out var ovEl) && ovEl.ValueKind == JsonValueKind.Object)
            {
                var ovChanges = new Dictionary<string, object?>(StringComparer.Ordinal);
                var effectiveUnits = ovEl.TryGetProperty("units", out var ovUnitsEl) && ovUnitsEl.ValueKind == JsonValueKind.String
                    ? ovUnitsEl.GetString() ?? topLevelUnits
                    : topLevelUnits;
                if (ovEl.TryGetProperty("changes", out var nestedChEl) && nestedChEl.ValueKind == JsonValueKind.Object)
                {
                    foreach (var prop in nestedChEl.EnumerateObject())
                        ovChanges[prop.Name] = prop.Value.Clone();
                }
                else
                {
                    foreach (var prop in ovEl.EnumerateObject())
                    {
                        if (prop.Name is "units" or "mode" or "mask_stack") continue;
                        ovChanges[prop.Name] = prop.Value.Clone();
                    }
                }
                if (ovEl.TryGetProperty("mask_stack", out var ovMsEl))
                    AgentV25ParameterMapper.AddMaskStack(ovChanges, ovMsEl.Clone());
                // 预览没有 mask_edit 回复，蒙版被拒时返回 InvalidParams 错误，避免代理把未改动的画面当成结果。
                var maskRes = AgentV25ParameterMapper.ResolveMaskEdit(ovChanges, cloned.LocalMasks, cloned.IsHDREditing);
                if (maskRes.IsRefused)
                {
                    var detailSuffix = string.IsNullOrWhiteSpace(maskRes.Detail) ? "" : $": {maskRes.Detail}";
                    throw new AgentRpcException(
                        AgentIpcErrorCode.InvalidParams,
                        $"Mask edit refused ({Native.WireReason(maskRes.Reason)}){detailSuffix}",
                        localizedUiMessage: maskRes.UiRefusal);
                }
                var leftOut = new List<string>();
                AgentV25ParameterMapper.ApplyChanges(
                    maskRes.Changes, cloned, ref lut, inspectorController.Films, mode: "diff", units: effectiveUnits,
                    preResolvedMasks: maskRes.HasChanges ? maskRes.Stack : null, leftOut: leftOut,
                    isRaster: documentController.File is { } file && LibraryEntry.IsRaster(file),
                    aiDenoisePreparing: workspaceController.AiJob.State.IsRunning);
                // 找不到或现在不能用的外观同样只能报错：回复里没有地方说明画面少了这一项。
                if (leftOut.Contains("looks.reference"))
                    throw new AgentRpcException(AgentIpcErrorCode.InvalidParams, "Unknown or unsupported value for looks.reference");
            }
            return (cloned, lut, BuildAgentAnchorsFromInspection(), cloned.IsHDREditing ? "hdr" : "sdr");
        }, System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);

        var (bytes, w, h, scopes) = await Task.Run(() =>
            RenderZeroWritePreviewAndScopes(candidateSettings, candidateLut, maxEdge, format, anchors), ct).ConfigureAwait(false);

        return new Dictionary<string, object?>
        {
            ["ok"] = true,
            ["zero_write"] = true,
            ["window_id"] = agentController!.WindowId,
            ["rendition"] = rendition,
            ["color_space"] = "sRGB",
            ["format"] = string.Equals(format, "png", StringComparison.OrdinalIgnoreCase) ? "png" : "jpeg",
            ["mime_type"] = string.Equals(format, "png", StringComparison.OrdinalIgnoreCase) ? "image/png" : "image/jpeg",
            ["width"] = w,
            ["height"] = h,
            ["image_base64"] = Convert.ToBase64String(bytes),
            ["scopes"] = scopes.ToDictionary()
        };
    }

    async Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleGetScopesAsync(JsonElement parameters, CancellationToken ct)
    {
        await Dispatcher.InvokeAsync(() => agentController!.EnsureExternalTakeoverEnabled(),
            System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);
        var reqAnchors = new List<AgentRegionAnchor>();
        if (parameters.TryGetProperty("anchors", out var anchEl) && anchEl.ValueKind == JsonValueKind.Array)
        {
            var i = 0;
            foreach (var item in anchEl.EnumerateArray())
            {
                if (item.ValueKind != JsonValueKind.Object) continue;
                i++;
                var id = item.TryGetProperty("id", out var idEl) && idEl.ValueKind == JsonValueKind.String ? idEl.GetString()! : $"anchor_{i}";
                var nx = item.TryGetProperty("norm_x", out var nxEl) && nxEl.TryGetDouble(out var nxV) ? nxV : 0.5;
                var ny = item.TryGetProperty("norm_y", out var nyEl) && nyEl.TryGetDouble(out var nyV) ? nyV : 0.5;
                var kind = item.TryGetProperty("kind", out var kEl) && kEl.ValueKind == JsonValueKind.String ? kEl.GetString()! : "sample";
                reqAnchors.Add(new AgentRegionAnchor(id, nx, ny, kind));
            }
        }

        var (existingImage, existingHist, curSettings, curLut, fallbackAnchors) = await Dispatcher.InvokeAsync(() =>
        {
            RequireTargetPhoto(TargetPhoto(parameters));
            var res = ActiveIsolatedMaskLayerId != null || previewController.ResultIsMaskIsolated ? null : previewController.Result;
            return (res?.Image, res?.Histogram, documentController.Settings.Capture().Restore(), documentController.Lut, BuildAgentAnchorsFromInspection());
        }, System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);

        var activeAnchors = reqAnchors.Count > 0 ? reqAnchors : fallbackAnchors;
        AgentScopesMetrics metrics;
        if (existingImage != null)
        {
            var (bgra8, w, h, stride) = await Task.Run(() => RenderEngine.ExtractBGRA8Preview(existingImage), ct).ConfigureAwait(false);
            metrics = AgentBshAnalyzer.DiagnoseBgra8(bgra8, w, h, stride, existingHist, activeAnchors);
        }
        else
        {
            var (_, _, _, s) = await Task.Run(() =>
                RenderZeroWritePreviewAndScopes(curSettings, curLut, 1024, "jpeg", activeAnchors), ct).ConfigureAwait(false);
            metrics = s;
        }
        var dict = metrics.ToDictionary();
        dict["window_id"] = agentController!.WindowId;
        return dict;
    }

    async Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleSnapshotAsync(JsonElement parameters, CancellationToken ct)
    {
        var name = parameters.TryGetProperty("name", out var nEl) && nEl.ValueKind == JsonValueKind.String
            ? nEl.GetString() ?? "Agent snapshot"
            : "Agent snapshot";
        var entry = await Dispatcher.InvokeAsync(() =>
        {
            agentController!.EnsureExternalTakeoverEnabled();
            if (contentChangedPromptActive) EnsureEditorNotBusyForAgent();
            if (documentController.File == null)
                throw new AgentRpcException(AgentIpcErrorCode.PhotoNotOpen, "No photo is currently open.");
            var store = documentController.Persistence.EnsureStore();
            var identity = CurrentOrReadViewSource();
            var lookKey = documentController.Settings.HasLook ? null : CurrentLookIdentity();
            var savedEdit = new SavedEdit(identity, documentController.Settings.Capture(), lookKey);
            return store.EnsurePreAgentBaselineSnapshot(identity, new PreAgentAutoSnapshotOptions("ipc-snapshot", name, CurrentSnapshotRendition), savedEdit);
        }, System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);

        return new Dictionary<string, object?>
        {
            ["ok"] = true,
            ["snapshot_id"] = entry.SnapshotId,
            ["name"] = entry.Name
        };
    }

    async Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleUndoAsync(JsonElement parameters, CancellationToken ct)
    {
        var sessionId = parameters.TryGetProperty("session_id", out var sidEl) && sidEl.ValueKind == JsonValueKind.String
            ? sidEl.GetString() : null;
        if (sessionId != null) agentController!.ThrowIfRevoked(sessionId);

        var undone = await Dispatcher.InvokeAsync(() =>
        {
            agentController!.EnsureExternalTakeoverEnabled();
            if (contentChangedPromptActive) EnsureEditorNotBusyForAgent();
            if (documentController.File is not { } file)
                throw new AgentRpcException(AgentIpcErrorCode.PhotoNotOpen, "No photo is currently open.");
            // 这个请求不询问用户，所以只能撤掉它自己在这次接管里写入的，用户的改动不归它撤。
            if (TransferSession.PhotoHistoryID(file, undo: true) is not { } id || !agentController.IsEditOfTakeover(sessionId, id))
                return false;
            var before = documentController.Settings.LocalMasks;
            var outcomes = TransferSession.UndoPhoto(file, id, HistoryTargetIsCurrent);
            AdoptAdjustmentOutcomes(outcomes, new Dictionary<string, Exception?>(StringComparer.OrdinalIgnoreCase));
            var applied = outcomes.Any(o => o.Status == AdjustmentStatus.Applied);
            if (applied) agentController.RecordUndo(file, before, documentController.Settings.LocalMasks, id);
            return applied;
        }, System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);

        return new Dictionary<string, object?> { ["ok"] = true, ["undone"] = undone };
    }

    async Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleReleaseAsync(JsonElement parameters, CancellationToken ct)
    {
        var sessionId = parameters.TryGetProperty("session_id", out var sidEl) && sidEl.ValueKind == JsonValueKind.String
            ? sidEl.GetString()
            : null;
        await Dispatcher.InvokeAsync(() => agentController?.ReleaseTakeover(sessionId),
            System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);
        return new Dictionary<string, object?> { ["ok"] = true, ["released"] = true };
    }

    async Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleStopAsync(JsonElement parameters, CancellationToken ct)
    {
        await Dispatcher.InvokeAsync(StopAgentTakeoverRequested,
            System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);
        return new Dictionary<string, object?> { ["ok"] = true, ["stopped"] = true };
    }

    private AgentTakeoverConfirmationWindow? takeoverPrompt;
    private Func<string>? agentNotice;

    private DarkroomAgentRunResult? ActiveProposal =>
        lastAssistantResult is { Succeeded: true, ZeroWritePreview: true } proposal ? proposal : null;

    // 换照片时方案已经清掉，这里是第二道锁。
    private bool IsForOpenPhoto(DarkroomAgentRunResult result) =>
        documentController.File != null && StringComparer.OrdinalIgnoreCase.Equals(result.PhotoPath, documentController.File);

    /// <summary>按下没松开的一笔、没结束的目标调整和滑块先收尾，自成一步撤销；不收尾的话，接管一锁上画布就会把它丢掉。</summary>
    private bool KeepUnfinishedEdits()
    {
        ResultCanvas.FinishLocalDrag();
        if (canvasController.CanvasProbes.IsHslTarget) EndHslTarget();
        if (canvasController.CanvasProbes.IsCurveTarget) EndCurveTarget();
        documentController.EditGesture = null;
        documentController.Interacting = false;
        return SaveEdits();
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
            if (!ReferenceEquals(agentController?.PendingTakeoverConfirmation, prompt)) return;
            // 窗口失去激活时会撤回没松开的一笔，所以要在弹出之前收尾。
            KeepUnfinishedEdits();
            takeoverPrompt = new AgentTakeoverConfirmationWindow(prompt)
            {
                Owner = IsVisible ? this : null
            };
            var result = takeoverPrompt.ShowDialog() == true && takeoverPrompt.Allowed;
            takeoverPrompt = null;
            if (ReferenceEquals(agentController?.PendingTakeoverConfirmation, prompt))
                agentController!.ResolveTakeoverConfirmation(result);
        });
    }

    // 来源说明最多能存 512 个字符，再长就整次都写不进去；和 Mac 一样只记要求的前 240 个。
    private static string AssistantSourceNote(string goal) => string.Concat(goal.EnumerateRunes().Take(240));

    private void ForgetAssistantProposal()
    {
        proposalResolutionCache.Clear();
        assistantPreviewStopped = false;
        lastAssistantGoal = null;
        lastAssistantResult = null;
        lastAssistantTransactionId = null;
        lastAssistantError = null;
        lastAssistantNotice = null;
        assistantTraces.Clear();
        agentNotice = null;
        agentController?.ClearAssistantZeroWritePreview();
    }

    // 画面还在重绘时，重绘完成的“预览 …”会马上把说明盖掉，所以由稳定下来的那一帧再说一次。
    private void SayAgentNotice(Func<string> text, bool error = false)
    {
        SetStatus(text, error);
        agentNotice = documentController.ExactReady ? null : text;
    }

    // 用户自己删掉了接管前的快照：再点也恢复不了，横幅一起收起。
    private void SayAgentBaselineIsGone()
    {
        agentController!.SetRecentAgentEditBanner(null);
        SayAgentNotice(() => Loc.Text("未找到此快照，可能已被删除。"), true);
    }

    private Func<string> StatusAfterRender(long openRevision, long editRevision, bool settled, Func<string> previewStatus)
    {
        var status = agentNotice ?? inspectorController.DeliverRenderNotices(openRevision, editRevision, settled, previewStatus);
        if (settled) agentNotice = null;
        return status;
    }

    // 侧栏关着时看不到方案卡片，画面也不能停在试看效果上；卡片写着正在试看，重新打开就接着试看。
    private void SyncAssistantPreviewWithSidebar()
    {
        if (agentController == null) return;
        if (!assistantSidebarVisible)
        {
            if (!agentController.IsAssistantPreviewActive) return;
            agentController.ClearAssistantZeroWritePreview();
        }
        else
        {
            if (assistantPreviewStopped || agentController.IsAssistantPreviewActive || ActiveProposal is not { } proposal || !IsForOpenPhoto(proposal)) return;
            var resolved = ResolveProposalOnCurrentPhoto(proposal);
            agentController.SetAssistantZeroWritePreview(resolved.PreviewSettings, resolved.PreviewFilmId);
        }
        Schedule();
    }

    private ResolvedDarkroomProposal ResolveProposalOnCurrentPhoto(DarkroomAgentRunResult proposal) =>
        DarkroomAgentOrchestrator.ResolveProposal(
            proposal, documentController.Settings, documentController.Lut, inspectorController.Films, proposalResolutionCache,
            isRaster: documentController.File is { } f && LibraryEntry.IsRaster(f));

    private string? ProposalMaskNotice() =>
        ActiveProposal is not { } proposal || !IsForOpenPhoto(proposal) ? null : ResolveProposalOnCurrentPhoto(proposal).MaskRefusal switch
        {
            null => null,
            Native.AgentMaskEditReason.ChangedSinceRead => Loc.Text("照片蒙版已更改，应用时将跳过蒙版部分。"),
            { } reason => AgentV25ParameterMapper.LocalizedMaskRefusal(reason)
        };

    private void EnsureEditorNotBusyForAgent()
    {
        if (documentController.Exporting || documentController.Closing || workspaceController.AiJob.State.IsRunning ||
            documentController.AutoAdjusting || canvasController.Transform.Active || contentChangedPromptActive)
            throw new AgentRpcException(AgentIpcErrorCode.Busy, "Editor is currently busy or in geometry draft.");
    }

    private static string? TargetPhoto(JsonElement parameters) =>
        parameters.TryGetProperty("target_photo_path", out var el) && el.ValueKind == JsonValueKind.String &&
        !string.IsNullOrWhiteSpace(el.GetString()) ? el.GetString() : null;

    /// <summary>返回现在开着的照片。请求点名的是另一张时拒绝，这时还没有弹过确认。</summary>
    private string RequireTargetPhoto(string? target, bool forEdit = false)
    {
        if (documentController.File is not { } file)
            throw new AgentRpcException(AgentIpcErrorCode.PhotoNotOpen, "No photo is currently open.");
        if (target == null || AgentPhotoPath.Same(target, file)) return file;
        if (forEdit) SayAgentNotice(() => Loc.Text("AI 助手的修改是给另一张照片的，没有应用。"), true);
        throw AgentRpcException.ForOtherPhoto(switchedWhileWaiting: false);
    }

    // 请求刚到、还没有弹确认时调用：接管一开始画布就锁上，所以收尾和开始接管要在同一次界面操作里。
    private Task BeginExternalEditAsync(string sessionId, AgentSessionSourceKind sourceKind, string sourceNote, string photo, CancellationToken ct)
    {
        RequireSamePhoto(photo);
        agentController!.EnsureNotBusyForExternal(sessionId);
        try { EnsureEditorNotBusyForAgent(); }
        catch (AgentRpcException)
        {
            SayAgentNotice(() => Loc.Text("AI 助手的修改没有应用。"), true);
            throw;
        }
        KeepUnfinishedEdits();
        ExitMaskLayerIsolation(reschedule: true);
        return agentController.RequestTakeoverApprovalIfNeededAsync(sessionId, sourceKind, sourceNote, ct);
    }

    private void RequireSamePhoto(string photo)
    {
        if (!StringComparer.OrdinalIgnoreCase.Equals(documentController.File, photo))
            throw AgentRpcException.ForOtherPhoto(switchedWhileWaiting: true);
    }

    // 确认之后、写入之前再核对一遍；不能写入时，由这次请求开始的接管也一起结束，但不算用户拒绝。
    private void RequireReadyForExternalEdit(string sessionId, string photo, bool startedTakeover)
    {
        try
        {
            RequireSamePhoto(photo);
            agentController!.ThrowIfRevoked(sessionId);
            EnsureEditorNotBusyForAgent();
        }
        catch (AgentRpcException)
        {
            if (startedTakeover) agentController!.ReleaseTakeover(sessionId);
            throw;
        }
    }

    private void ReportAgentEditFailure(string sessionId, Exception error)
    {
        string Text() => (error as AgentRpcException)?.LocalizedUiMessage ?? Loc.Text("AI 助手的修改没有应用。");
        agentController?.RecordStep(sessionId, Text(), "apply_edits", []);
        SayAgentNotice(Text, true);
    }

    private sealed class MainWindowDarkroomEnvironmentAdapter : IDarkroomEnvironmentAdapter
    {
        private readonly MainWindow owner;
        private readonly string sessionId;

        private LocalMaskStackSettings? planMasks; // 计划开始时照片上的蒙版，也就是助手看到的那一份

        public AgentMutationOutcome? CommitOutcome { get; private set; }

        public MainWindowDarkroomEnvironmentAdapter(MainWindow owner, string sessionId)
        {
            this.owner = owner;
            this.sessionId = sessionId;
        }

        public Adjustments CaptureCurrentSettings()
        {
            Adjustments Capture()
            {
                var s = owner.documentController.Settings.Capture().Restore();
                if (owner.documentController.Settings.AsShot is { } wb) s.ResolveWhiteBalance(wb);
                planMasks ??= s.LocalMasks;
                return s;
            }
            return owner.Dispatcher.CheckAccess() ? Capture() : owner.Dispatcher.Invoke(Capture);
        }

        bool IDarkroomEnvironmentAdapter.IsRaster() =>
            owner.Dispatcher.CheckAccess()
                ? owner.documentController.File is { } f && LibraryEntry.IsRaster(f)
                : owner.Dispatcher.Invoke(() => owner.documentController.File is { } f && LibraryEntry.IsRaster(f));

        public string? CaptureCurrentFilmId() =>
            owner.Dispatcher.CheckAccess()
                ? owner.documentController.Lut
                : owner.Dispatcher.Invoke(() => owner.documentController.Lut);

        IReadOnlyList<FilmEntry>? IDarkroomEnvironmentAdapter.CaptureAvailableFilms() =>
            owner.Dispatcher.CheckAccess()
                ? owner.inspectorController.Films.ToArray()
                : owner.Dispatcher.Invoke(() => owner.inspectorController.Films.ToArray());

        public async Task<(byte[] JpegBytes, AgentScopesMetrics Scopes)> RenderAndDiagnoseAsync(
            Adjustments candidateSettings,
            string? candidateFilmId,
            IReadOnlyList<AgentRegionAnchor> anchors,
            CancellationToken cancellationToken)
        {
            var (bytes, _, _, scopes) = await Task.Run(() =>
                owner.RenderZeroWritePreviewAndScopes(candidateSettings, candidateFilmId, 1024, "jpeg", anchors),
                cancellationToken).ConfigureAwait(false);
            return (bytes, scopes);
        }

        public async Task<bool> CommitSettingsAsync(
            Adjustments targetSettings,
            string? targetFilmId,
            IReadOnlyDictionary<string, object?> netDiffChanges,
            string summaryLabel,
            CancellationToken cancellationToken)
        {
            return await owner.Dispatcher.InvokeAsync(() =>
            {
                CommitOutcome = owner.ApplyAgentMutation(
                    sessionId,
                    netDiffChanges,
                    mode: "diff",
                    units: "ui",
                    confirmLargeJump: true,
                    sourceKind: AgentSessionSourceKind.Assistant,
                    sourceNote: AssistantSourceNote(summaryLabel),
                    undoGroupLabel: Loc.Text("暗房助手"),
                    disambiguateDiffTargets: false,
                    knownMasks: planMasks,
                    isNetDiff: true);
                return true;
            }, System.Windows.Threading.DispatcherPriority.Normal, cancellationToken).Task.ConfigureAwait(false);
        }
    }
}
