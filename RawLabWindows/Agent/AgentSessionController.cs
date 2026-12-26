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
    private readonly Dictionary<(string Session, string Photo), EditSnapshotEntry> baselineSnapshots = [];
    // 外部助手最近一次 get_state 看到的照片和蒙版。整个窗口一份；蒙版为 null 表示没读过，或者读过之后接管已经结束。
    private (string Photo, LocalMaskStackSettings? Masks)? lastRead;
    private readonly List<AgentStepRecord> steps = [];
    private CancellationTokenSource? activeOperationCts;

    private TaskCompletionSource<bool?>? takeoverTcs;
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
            if (PendingTakeoverConfirmation != null)
            {
                throw new AgentRpcException(AgentIpcErrorCode.Busy,
                    "A takeover confirmation dialog is already awaiting user response.",
                    new Dictionary<string, object?> { ["window_id"] = WindowId });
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
            ForgetTakeoverLocked();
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
        TaskCompletionSource<bool?> tcs;
        lock (gate)
        {
            prompt = new PendingTakeoverConfirmation(sessionId, sourceKind, sourceNote, WindowId);
            PendingTakeoverConfirmation = prompt;
            tcs = new TaskCompletionSource<bool?>(TaskCreationOptions.RunContinuationsAsynchronously);
            takeoverTcs = tcs;
        }

        StateChanged?.Invoke();
        TakeoverConfirmationRequested?.Invoke(prompt);

        using var timeoutCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        timeoutCts.CancelAfter(TimeSpan.FromSeconds(Math.Max(0.2, ConfirmationTimeoutSeconds)));
        using var reg = timeoutCts.Token.Register(() => ResolveTakeoverConfirmation(false));

        var allowed = await tcs.Task.ConfigureAwait(false);
        if (allowed == null) throw AgentRpcException.ForOtherPhoto(switchedWhileWaiting: true);
        var accepted = false;
        lock (gate)
        {
            if (allowed == true && !revokedSessionIds.Contains(sessionId) && SettingsStore.IpcTakeoverEnabled && !IsNativeAssistantRunning)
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

    public void ResolveTakeoverConfirmation(bool allowed) => CompleteTakeoverConfirmation(allowed);

    /// <summary>等待确认时换了照片：这次请求作废，但用户没有拒绝，同一个会话之后可以再问。</summary>
    public void CancelTakeoverConfirmation()
    {
        if (PendingTakeoverConfirmation != null) CompleteTakeoverConfirmation(null);
    }

    private void CompleteTakeoverConfirmation(bool? allowed)
    {
        TaskCompletionSource<bool?>? tcs;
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

    public EditSnapshotEntry? GetBaselineSnapshot(string sessionId, string photo)
    {
        lock (gate) { return baselineSnapshots.GetValueOrDefault(BaselineKey(sessionId, photo)); }
    }

    public void RecordBaselineSnapshot(string sessionId, string photo, EditSnapshotEntry entry)
    {
        lock (gate) { baselineSnapshots[BaselineKey(sessionId, photo)] = entry; }
    }

    private static (string, string) BaselineKey(string sessionId, string photo) => (sessionId, photo.ToUpperInvariant());

    internal string? LastReadPhoto
    {
        get { lock (gate) return lastRead?.Photo; }
    }

    internal void RecordRead(string photo, LocalMaskStackSettings masks)
    {
        lock (gate) { lastRead = (photo, masks); }
    }

    /// <summary>外部助手看到的这张照片的蒙版；没读过就是空的一叠，核心会拒绝改动任何已有图层。</summary>
    internal LocalMaskStackSettings MasksLastRead(string photo)
    {
        (string Photo, LocalMaskStackSettings? Masks)? read;
        lock (gate) { read = lastRead; }
        return read is { Masks: { } masks } known && AgentPhotoPath.Same(known.Photo, photo) ? masks : new();
    }

    /// <summary>外部助手自己写入之后，它就知道现在的蒙版；写入前已经和它看到的不一样时，仍以它看到的为准。</summary>
    internal void RenewReadMasks(string photo, LocalMaskStackSettings before, LocalMaskStackSettings now)
    {
        lock (gate)
        {
            if (lastRead is { Masks: { } masks } read && AgentPhotoPath.Same(read.Photo, photo) && masks.Equals(before))
                lastRead = (read.Photo, now);
        }
    }

    // 接管结束后用户可能接着修图：旧基准不能再拿来恢复，助手看到的蒙版也要重新读。
    private void ForgetTakeoverLocked()
    {
        baselineSnapshots.Clear();
        if (lastRead is { } read) lastRead = (read.Photo, null);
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
        TaskCompletionSource<bool?>? tcs;
        lock (gate)
        {
            if (ActiveExternalSessionId != null)
            {
                revokedSessionIds.Add(ActiveExternalSessionId);
                approvedSessionIds.Remove(ActiveExternalSessionId);
            }
            ForgetTakeoverLocked();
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
                ForgetTakeoverLocked();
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
