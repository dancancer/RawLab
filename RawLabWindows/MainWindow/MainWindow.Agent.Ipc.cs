using System.IO;
using System.Text.Json;
using System.Windows;
using RawLab.Windows.Agent;

namespace RawLab.Windows;

public partial class MainWindow : IAgentWindowRpcHandler
{
    // ---- IAgentWindowRpcHandler ----

    Dictionary<string, object?> IAgentWindowRpcHandler.HandleCapabilities() => new()
    {
        ["version"] = 1,
        ["window_id"] = agentController?.WindowId ?? "",
        ["takeover_enabled"] = agentSettingsStore?.IpcTakeoverEnabled ?? true,
        ["is_takeover_active"] = IsAgentTakeoverLocked,
        ["has_open_photo"] = documentController.File != null,
        ["photo_path"] = documentController.File,
        ["v25_parameter_count"] = AdjustmentFieldSpec.V25ParameterList.Count,
        ["transports"] = new[] { "named_pipe" },
        ["methods"] = new[]
        {
            "capabilities", "auth.authenticate", "get_state", "apply_edits",
            "render_preview", "get_scopes", "snapshot", "undo", "release", "end_session", "stop"
        }
    };

    Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleGetStateAsync(CancellationToken ct) =>
        Dispatcher.InvokeAsync(() =>
        {
            if (documentController.File is not { } file)
                throw new AgentRpcException(AgentIpcErrorCode.PhotoNotOpen, "No photo is currently open.");
            var isRaw = !LibraryEntry.IsRaster(file);
            return AgentV25ParameterMapper.SnapshotState(
                documentController.Settings,
                documentController.Lut,
                file,
                agentController!.WindowId,
                isRaw);
        }, System.Windows.Threading.DispatcherPriority.Normal, ct).Task;

    async Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleApplyEditsAsync(JsonElement parameters, CancellationToken ct)
    {
        var sessionId = parameters.TryGetProperty("session_id", out var sidEl) && sidEl.ValueKind == JsonValueKind.String
            ? sidEl.GetString()!
            : "external-session-" + Guid.NewGuid().ToString("N")[..8];
        var sourceKind = AgentSessionSourceKindExtensions.ParseOrDefault(
            parameters.TryGetProperty("source_kind", out var skEl) && skEl.ValueKind == JsonValueKind.String
                ? skEl.GetString()
                : null);
        var sourceNote = parameters.TryGetProperty("source_note", out var snEl) && snEl.ValueKind == JsonValueKind.String
            ? snEl.GetString()!
            : sourceKind.ToWireString();

        await agentController!.RequestTakeoverApprovalIfNeededAsync(sessionId, sourceKind, sourceNote, ct).ConfigureAwait(false);
        agentController.ThrowIfRevoked(sessionId);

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
        if (parameters.TryGetProperty("mask_stack", out var msEl))
        {
            changes["local.masks"] = msEl.Clone();
        }

        var outcome = await Dispatcher.InvokeAsync(() =>
        {
            agentController.ThrowIfRevoked(sessionId);
            return ApplyAgentMutation(
                sessionId,
                changes,
                mode,
                units,
                confirmLargeJump,
                sourceKind,
                sourceNote,
                undoGroupLabel: undoLabel);
        }, System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);

        return new Dictionary<string, object?>
        {
            ["ok"] = true,
            ["session_id"] = sessionId,
            ["baseline_snapshot_id"] = outcome.BaselineSnapshot.SnapshotId,
            ["applied_fields"] = outcome.AppliedFields,
            ["clamped_fields"] = outcome.ClampedFields,
            ["provenance"] = new Dictionary<string, object?>
            {
                ["source_kind"] = sourceKind.ToWireString(),
                ["source_note"] = sourceNote
            },
            ["state_ui"] = outcome.StateUi
        };
    }

    async Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleRenderPreviewAsync(JsonElement parameters, CancellationToken ct)
    {
        if (parameters.TryGetProperty("session_id", out var sidEl) && sidEl.ValueKind == JsonValueKind.String)
            agentController!.ThrowIfRevoked(sidEl.GetString()!);

        var maxEdge = parameters.TryGetProperty("max_edge_px", out var edgeEl) && edgeEl.TryGetInt32(out var edgeVal)
            ? edgeVal
            : 1024;
        var format = parameters.TryGetProperty("format", out var fmtEl) && fmtEl.ValueKind == JsonValueKind.String
            ? fmtEl.GetString() ?? "jpeg"
            : "jpeg";

        var (candidateSettings, candidateLut, anchors) = await Dispatcher.InvokeAsync(() =>
        {
            if (documentController.File == null)
                throw new AgentRpcException(AgentIpcErrorCode.PhotoNotOpen, "No photo is currently open.");
            var cloned = documentController.Settings.Capture().Restore();
            if (documentController.Settings.AsShot is { } wb) cloned.ResolveWhiteBalance(wb);
            var lut = documentController.Lut;

            if (parameters.TryGetProperty("adjustments_override", out var ovEl) && ovEl.ValueKind == JsonValueKind.Object)
            {
                var ovChanges = new Dictionary<string, object?>(StringComparer.Ordinal);
                foreach (var prop in ovEl.EnumerateObject())
                {
                    if (prop.Name == "mask_stack") ovChanges["local.masks"] = prop.Value.Clone();
                    else ovChanges[prop.Name] = prop.Value.Clone();
                }
                AgentV25ParameterMapper.ApplyChanges(ovChanges, cloned, ref lut, inspectorController.Films, mode: "diff", units: "ui");
            }
            return (cloned, lut, BuildAgentAnchorsFromInspection());
        }, System.Windows.Threading.DispatcherPriority.Normal, ct).Task.ConfigureAwait(false);

        var (bytes, w, h, scopes) = await Task.Run(() =>
            RenderZeroWritePreviewAndScopes(candidateSettings, candidateLut, maxEdge, format, anchors), ct).ConfigureAwait(false);

        return new Dictionary<string, object?>
        {
            ["ok"] = true,
            ["zero_write"] = true,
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
            if (documentController.File == null)
                throw new AgentRpcException(AgentIpcErrorCode.PhotoNotOpen, "No photo is currently open.");
            var res = previewController.Result;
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
        return metrics.ToDictionary();
    }

    async Task<Dictionary<string, object?>> IAgentWindowRpcHandler.HandleSnapshotAsync(JsonElement parameters, CancellationToken ct)
    {
        var name = parameters.TryGetProperty("name", out var nEl) && nEl.ValueKind == JsonValueKind.String
            ? nEl.GetString() ?? "Agent snapshot"
            : "Agent snapshot";
        var entry = await Dispatcher.InvokeAsync(() =>
        {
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
        if (parameters.TryGetProperty("session_id", out var sidEl) && sidEl.ValueKind == JsonValueKind.String)
            agentController!.ThrowIfRevoked(sidEl.GetString()!);

        var undone = await Dispatcher.InvokeAsync(() =>
        {
            if (documentController.File is not { } file)
                throw new AgentRpcException(AgentIpcErrorCode.PhotoNotOpen, "No photo is currently open.");
            if (TransferSession.PhotoHistoryID(file, undo: true) is not { } id)
                return false;
            var outcomes = TransferSession.UndoPhoto(file, id, HistoryTargetIsCurrent);
            AdoptAdjustmentOutcomes(outcomes, new Dictionary<string, Exception?>(StringComparer.OrdinalIgnoreCase));
            return outcomes.Any(o => o.Status == AdjustmentStatus.Applied);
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

    private sealed class MainWindowDarkroomEnvironmentAdapter : IDarkroomEnvironmentAdapter
    {
        private readonly MainWindow owner;
        private readonly string sessionId;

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
                return s;
            }
            return owner.Dispatcher.CheckAccess() ? Capture() : owner.Dispatcher.Invoke(Capture);
        }

        public string? CaptureCurrentFilmId() =>
            owner.Dispatcher.CheckAccess()
                ? owner.documentController.Lut
                : owner.Dispatcher.Invoke(() => owner.documentController.Lut);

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
                var outcome = owner.ApplyAgentMutation(
                    sessionId,
                    netDiffChanges,
                    mode: "diff",
                    units: "ui",
                    confirmLargeJump: true,
                    sourceKind: AgentSessionSourceKind.Assistant,
                    sourceNote: summaryLabel);
                owner.lastAssistantTransactionId = outcome.TransactionId;
                return true;
            }, System.Windows.Threading.DispatcherPriority.Normal, cancellationToken).Task.ConfigureAwait(false);
        }
    }
}
