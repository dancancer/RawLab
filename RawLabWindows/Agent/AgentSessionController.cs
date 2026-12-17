namespace RawLab.Windows.Agent;

public sealed record PendingTakeoverConfirmation(
    string SessionId,
    AgentSessionSourceKind SourceKind,
    string SourceNote,
    string WindowId);

public sealed record PendingCloudUploadConsent(
    AgentVlmProviderKind ProviderKind,
    string EndpointHost,
    string ModelName);

public sealed record RecentAgentEditBannerState(
    string PhotoPath,
    string SnapshotId,
    string Summary,
    DateTimeOffset AppliedAt);

public sealed class AgentSessionController
{
    private readonly object gate = new();
    private readonly HashSet<string> approvedSessionIds = new(StringComparer.Ordinal);
    private readonly HashSet<string> revokedSessionIds = new(StringComparer.Ordinal);
    private readonly Dictionary<string, EditSnapshotEntry> baselineSnapshots = new(StringComparer.Ordinal);
    private readonly List<AgentStepRecord> steps = [];
    private CancellationTokenSource? activeOperationCts;

    private TaskCompletionSource<bool>? takeoverTcs;
    private TaskCompletionSource<bool>? cloudConsentTcs;

    public AgentSessionController(
        DarkroomAgentSettingsStore settingsStore,
        string? windowId = null)
    {
        SettingsStore = settingsStore ?? throw new ArgumentNullException(nameof(settingsStore));
        WindowId = string.IsNullOrWhiteSpace(windowId) ? Guid.NewGuid().ToString("N")[..12] : windowId;
    }

    public DarkroomAgentSettingsStore SettingsStore { get; }
    public string WindowId { get; }
    public double ConfirmationTimeoutSeconds { get; set; } = 60.0;

    /// <summary>
    /// Test-only hook to deterministically accept/reject takeover prompts without displaying a WPF modal.
    /// </summary>
    public bool? AutoTakeoverDecisionForTesting { get; set; }

    public string? ActiveExternalSessionId { get; private set; }
    public bool IsNativeAssistantRunning { get; private set; }
    public AgentSessionSourceKind ActiveSourceKind { get; private set; } = AgentSessionSourceKind.Mcp;
    public string ActiveSourceLabel { get; private set; } = "";
    public PendingTakeoverConfirmation? PendingTakeoverConfirmation { get; private set; }
    public PendingCloudUploadConsent? PendingCloudUploadConsent { get; private set; }
    public RecentAgentEditBannerState? RecentAgentEditBanner { get; private set; }

    public bool IsAssistantPreviewActive { get; private set; }
    public Adjustments? AssistantPreviewSettings { get; private set; }
    public string? AssistantPreviewLut { get; private set; }

    public bool IsTakeoverActive
    {
        get { lock (gate) return ActiveExternalSessionId != null || IsNativeAssistantRunning; }
    }

    public bool IsTakeoverLocked => IsTakeoverActive;

    public IReadOnlyList<AgentStepRecord> Steps
    {
        get { lock (gate) return steps.ToList(); }
    }

    public event Action? StateChanged;
    public event Action<PendingTakeoverConfirmation>? TakeoverConfirmationRequested;
    public event Action<PendingCloudUploadConsent>? CloudUploadConsentRequested;

    public CancellationToken BeginOrGetOperationToken()
    {
        lock (gate)
        {
            activeOperationCts ??= new CancellationTokenSource();
            return activeOperationCts.Token;
        }
    }

    public void EnsureExternalTakeoverEnabled()
    {
        if (!SettingsStore.IpcTakeoverEnabled)
        {
            throw new AgentRpcException(AgentIpcErrorCode.PermissionDenied,
                "External Agent takeover is disabled in RawLab Settings.",
                new Dictionary<string, object?> { ["reason"] = "permission_denied", ["window_id"] = WindowId });
        }
    }

    public bool IsSessionRevoked(string sessionId)
    {
        lock (gate) return revokedSessionIds.Contains(sessionId);
    }

    public void ThrowIfRevoked(string sessionId)
    {
        if (IsSessionRevoked(sessionId))
        {
            throw new AgentRpcException(AgentIpcErrorCode.UserRevoked,
                "Agent takeover was denied or stopped by the user.",
                new Dictionary<string, object?> { ["window_id"] = WindowId, ["session_id"] = sessionId });
        }
    }

    public void EnsureNotBusyForExternal(string sessionId)
    {
        lock (gate)
        {
            if (IsNativeAssistantRunning)
            {
                throw new AgentRpcException(AgentIpcErrorCode.Busy,
                    "Darkroom Assistant (#784) is currently running.",
                    new Dictionary<string, object?> { ["window_id"] = WindowId });
            }
            if (ActiveExternalSessionId != null && !string.Equals(ActiveExternalSessionId, sessionId, StringComparison.Ordinal))
            {
                throw new AgentRpcException(AgentIpcErrorCode.Busy,
                    $"Another external Agent session ('{ActiveExternalSessionId}') is active.",
                    new Dictionary<string, object?> { ["window_id"] = WindowId, ["active_session_id"] = ActiveExternalSessionId });
            }
        }
    }

    public void BeginNativeAssistantSession(string sessionId, string sourceLabel)
    {
        lock (gate)
        {
            if (ActiveExternalSessionId != null || IsNativeAssistantRunning)
            {
                throw new AgentRpcException(AgentIpcErrorCode.Busy,
                    "An active Agent takeover session is already in progress.",
                    new Dictionary<string, object?> { ["window_id"] = WindowId });
            }
            IsNativeAssistantRunning = true;
            ActiveSourceKind = AgentSessionSourceKind.Assistant;
            ActiveSourceLabel = string.IsNullOrWhiteSpace(sourceLabel) ? "Darkroom Assistant" : sourceLabel;
            revokedSessionIds.Remove(sessionId);
            activeOperationCts?.Dispose();
            activeOperationCts = new CancellationTokenSource();
        }
        StateChanged?.Invoke();
    }

    public void EndNativeAssistantSession()
    {
        lock (gate)
        {
            IsNativeAssistantRunning = false;
            if (ActiveExternalSessionId == null)
            {
                ActiveSourceLabel = "";
                activeOperationCts?.Dispose();
                activeOperationCts = null;
            }
        }
        StateChanged?.Invoke();
    }

    public async Task RequestTakeoverApprovalIfNeededAsync(
        string sessionId,
        AgentSessionSourceKind sourceKind,
        string sourceNote,
        CancellationToken cancellationToken = default)
    {
        EnsureExternalTakeoverEnabled();
        ThrowIfRevoked(sessionId);
        EnsureNotBusyForExternal(sessionId);

        lock (gate)
        {
            if (approvedSessionIds.Contains(sessionId))
            {
                BeginOrContinueExternalLocked(sessionId, sourceKind, sourceNote);
                StateChanged?.Invoke();
                return;
            }
        }

        if (AutoTakeoverDecisionForTesting is { } testDecision)
        {
            lock (gate)
            {
                if (testDecision)
                {
                    approvedSessionIds.Add(sessionId);
                    BeginOrContinueExternalLocked(sessionId, sourceKind, sourceNote);
                }
                else
                {
                    revokedSessionIds.Add(sessionId);
                }
            }
            StateChanged?.Invoke();
            if (!testDecision)
            {
                throw new AgentRpcException(AgentIpcErrorCode.UserRevoked,
                    "Agent takeover was denied or stopped by the user.",
                    new Dictionary<string, object?> { ["window_id"] = WindowId, ["session_id"] = sessionId });
            }
            return;
        }

        PendingTakeoverConfirmation prompt;
        TaskCompletionSource<bool> tcs;
        lock (gate)
        {
            if (PendingTakeoverConfirmation != null)
            {
                throw new AgentRpcException(AgentIpcErrorCode.Busy,
                    "A takeover confirmation dialog is already awaiting user response.",
                    new Dictionary<string, object?> { ["window_id"] = WindowId });
            }
            prompt = new PendingTakeoverConfirmation(sessionId, sourceKind, sourceNote, WindowId);
            PendingTakeoverConfirmation = prompt;
            tcs = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            takeoverTcs = tcs;
        }

        StateChanged?.Invoke();
        TakeoverConfirmationRequested?.Invoke(prompt);

        using var timeoutCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        timeoutCts.CancelAfter(TimeSpan.FromSeconds(Math.Max(0.2, ConfirmationTimeoutSeconds)));
        using var reg = timeoutCts.Token.Register(() => ResolveTakeoverConfirmation(false));

        var allowed = await tcs.Task.ConfigureAwait(false);
        var accepted = false;
        lock (gate)
        {
            if (allowed && !revokedSessionIds.Contains(sessionId) && SettingsStore.IpcTakeoverEnabled && !IsNativeAssistantRunning)
            {
                approvedSessionIds.Add(sessionId);
                BeginOrContinueExternalLocked(sessionId, sourceKind, sourceNote);
                accepted = true;
            }
            else
            {
                revokedSessionIds.Add(sessionId);
            }
        }
        StateChanged?.Invoke();
        if (!accepted)
        {
            throw new AgentRpcException(AgentIpcErrorCode.UserRevoked,
                "Agent takeover was denied or stopped by the user.",
                new Dictionary<string, object?> { ["window_id"] = WindowId, ["session_id"] = sessionId });
        }
    }

    public void ResolveTakeoverConfirmation(bool allowed)
    {
        TaskCompletionSource<bool>? tcs;
        lock (gate)
        {
            PendingTakeoverConfirmation = null;
            tcs = takeoverTcs;
            takeoverTcs = null;
        }
        tcs?.TrySetResult(allowed);
        StateChanged?.Invoke();
    }

    public async Task<bool> RequestCloudUploadConsentIfNeededAsync()
    {
        var config = SettingsStore.VlmConfig;
        if (!config.ProviderKind.IsCloud() || config.CloudUploadConsentGranted)
            return true;

        PendingCloudUploadConsent prompt;
        TaskCompletionSource<bool> tcs;
        lock (gate)
        {
            if (PendingCloudUploadConsent != null) return false;
            var host = Uri.TryCreate(config.EndpointUrl, UriKind.Absolute, out var uri) ? uri.Host : config.EndpointUrl;
            prompt = new PendingCloudUploadConsent(config.ProviderKind, host, config.ModelName);
            PendingCloudUploadConsent = prompt;
            tcs = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            cloudConsentTcs = tcs;
        }

        StateChanged?.Invoke();
        CloudUploadConsentRequested?.Invoke(prompt);
        var granted = await tcs.Task.ConfigureAwait(false);
        if (granted)
        {
            SettingsStore.VlmConfig = SettingsStore.VlmConfig with { CloudUploadConsentGranted = true };
        }
        StateChanged?.Invoke();
        return granted;
    }

    public void ResolveCloudUploadConsent(bool granted)
    {
        TaskCompletionSource<bool>? tcs;
        lock (gate)
        {
            PendingCloudUploadConsent = null;
            tcs = cloudConsentTcs;
            cloudConsentTcs = null;
        }
        tcs?.TrySetResult(granted);
        StateChanged?.Invoke();
    }

    public void RecordStep(string sessionId, string summary, string method, IReadOnlyList<string> changedFields)
    {
        lock (gate)
        {
            steps.Add(new AgentStepRecord(
                Id: Guid.NewGuid().ToString("N")[..10],
                SessionId: sessionId,
                Timestamp: DateTimeOffset.UtcNow,
                Summary: summary,
                Method: method,
                ChangedFields: changedFields));
            if (steps.Count > 100) steps.RemoveAt(0);
        }
        StateChanged?.Invoke();
    }

    public EditSnapshotEntry? GetBaselineSnapshot(string sessionId)
    {
        lock (gate) { return baselineSnapshots.TryGetValue(sessionId, out var entry) ? entry : null; }
    }

    public void RecordBaselineSnapshot(string sessionId, EditSnapshotEntry entry)
    {
        lock (gate) { baselineSnapshots[sessionId] = entry; }
    }

    public void SetRecentAgentEditBanner(RecentAgentEditBannerState? banner)
    {
        lock (gate) { RecentAgentEditBanner = banner; }
        StateChanged?.Invoke();
    }

    public void SetAssistantZeroWritePreview(Adjustments? settings, string? lut)
    {
        lock (gate)
        {
            if (settings == null)
            {
                IsAssistantPreviewActive = false;
                AssistantPreviewSettings = null;
                AssistantPreviewLut = null;
            }
            else
            {
                IsAssistantPreviewActive = true;
                AssistantPreviewSettings = settings;
                AssistantPreviewLut = lut;
            }
        }
        StateChanged?.Invoke();
    }

    public void ClearAssistantZeroWritePreview() => SetAssistantZeroWritePreview(null, null);

    public void StopActiveTakeover()
    {
        CancellationTokenSource? cts;
        TaskCompletionSource<bool>? tcs;
        lock (gate)
        {
            if (ActiveExternalSessionId != null)
            {
                revokedSessionIds.Add(ActiveExternalSessionId);
                approvedSessionIds.Remove(ActiveExternalSessionId);
            }
            ActiveExternalSessionId = null;
            IsNativeAssistantRunning = false;
            ActiveSourceLabel = "";
            PendingTakeoverConfirmation = null;
            tcs = takeoverTcs;
            takeoverTcs = null;
            cts = activeOperationCts;
            activeOperationCts = null;
        }
        tcs?.TrySetResult(false);
        try { cts?.Cancel(); } catch { }
        try { cts?.Dispose(); } catch { }
        StateChanged?.Invoke();
    }

    public void ReleaseTakeover(string? sessionId = null)
    {
        lock (gate)
        {
            if (sessionId == null || string.Equals(ActiveExternalSessionId, sessionId, StringComparison.Ordinal))
            {
                ActiveExternalSessionId = null;
                if (!IsNativeAssistantRunning)
                    ActiveSourceLabel = "";
            }
        }
        StateChanged?.Invoke();
    }

    private void BeginOrContinueExternalLocked(string sessionId, AgentSessionSourceKind sourceKind, string sourceNote)
    {
        ActiveExternalSessionId = sessionId;
        ActiveSourceKind = sourceKind;
        ActiveSourceLabel = string.IsNullOrWhiteSpace(sourceNote) ? sourceKind.ToWireString() : sourceNote;
        activeOperationCts ??= new CancellationTokenSource();
    }
}
