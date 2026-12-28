namespace RawLab.Windows.Agent;

public sealed record DarkroomStepTrace(
    int StepIndex,
    bool IsConvergencePass,
    string Reasoning,
    string Mode,
    IReadOnlyDictionary<string, object?> AppliedChanges,
    IReadOnlyList<string> ClampedOrScrubbedFields,
    bool PreservedExistingMasks,
    AgentScopesMetrics? ScopesAfter,
    string? MaskRefusalNotice = null);

public sealed record DarkroomAgentRunResult(
    bool Succeeded,
    bool ZeroWritePreview,
    bool CancelledByUser,
    string? FailureReason,
    IReadOnlyList<DarkroomStepTrace> Steps,
    IReadOnlyDictionary<string, object?> FinalUiState,
    IReadOnlyDictionary<string, object?> NetDiff,
    IReadOnlyList<string> AllClampedOrScrubbedFields,
    bool PreservedExistingMasks,
    Adjustments FinalSettings,
    string? FinalFilmId,
    LocalMaskStackSettings? BaseMasks = null,
    bool MasksSkippedBecauseChanged = false,
    string? PhotoPath = null);

/// <param name="MaskRefusal">蒙版部分不能应用的原因；没有蒙版部分或可以应用时为 null。</param>
internal sealed record ResolvedDarkroomProposal(
    IReadOnlyDictionary<string, object?> DiffChanges,
    Adjustments PreviewSettings,
    string? PreviewFilmId,
    Native.AgentMaskEditReason? MaskRefusal);

public interface IDarkroomEnvironmentAdapter
{
    Adjustments CaptureCurrentSettings();
    string? CaptureCurrentFilmId();
    internal IReadOnlyList<FilmEntry>? CaptureAvailableFilms() => null;
    internal bool IsRaster() => false;
    Task<(byte[] JpegBytes, AgentScopesMetrics Scopes)> RenderAndDiagnoseAsync(
        Adjustments candidateSettings,
        string? candidateFilmId,
        IReadOnlyList<AgentRegionAnchor> anchors,
        CancellationToken cancellationToken);
    Task<bool> CommitSettingsAsync(
        Adjustments targetSettings,
        string? targetFilmId,
        IReadOnlyDictionary<string, object?> netDiffChanges,
        string summaryLabel,
        CancellationToken cancellationToken);
}

public sealed partial class DarkroomAgentOrchestrator
{
    public const int MaxReasoningSteps = AgentPolicy.NominalMaxPlanSteps;
    public const int MaxConvergencePasses = AgentPolicy.MaxAutoConvergenceSteps;

    private readonly IAgentVlmClient vlmClient;
    private readonly IDarkroomEnvironmentAdapter environment;

    public DarkroomAgentOrchestrator(IAgentVlmClient vlmClient, IDarkroomEnvironmentAdapter environment)
    {
        this.vlmClient = vlmClient ?? throw new ArgumentNullException(nameof(vlmClient));
        this.environment = environment ?? throw new ArgumentNullException(nameof(environment));
    }

    public async Task<DarkroomAgentRunResult> RunAsync(
        string userGoal,
        AgentVlmProviderConfig providerConfig,
        string? apiKey,
        bool zeroWritePreview,
        IReadOnlyList<AgentRegionAnchor>? anchors = null,
        Func<Task<bool>>? requestCloudUploadConsentAsync = null,
        Func<AgentJumpCheckResult, Task<bool>>? confirmLargeJumpAsync = null,
        Action<DarkroomStepTrace>? onStepCompleted = null,
        int maxSteps = MaxReasoningSteps, string? skillProfile = null, string? customSkillMarkdown = null,
        CancellationToken cancellationToken = default)
    {
        var boundedMaxSteps = Math.Clamp(maxSteps, 1, MaxReasoningSteps);
        var activeAnchors = anchors ?? [];

        HttpAgentVlmClient.ValidatePreconditions(providerConfig, apiKey);

        var effectiveConfig = providerConfig;
        if (providerConfig.ProviderKind.IsCloud() && !providerConfig.CloudUploadConsentGranted)
        {
            var granted = requestCloudUploadConsentAsync != null &&
                          await requestCloudUploadConsentAsync().ConfigureAwait(false);
            if (!granted)
            {
                return BuildAbortedResult(environment.CaptureCurrentSettings(), environment.CaptureCurrentFilmId(),
                    zeroWritePreview, cancelled: true, "Cloud preview upload consent was declined.");
            }
            effectiveConfig = providerConfig with { CloudUploadConsentGranted = true };
        }

        var workingSettings = environment.CaptureCurrentSettings().Capture().Restore();
        var workingFilmId = environment.CaptureCurrentFilmId();
        var availableFilms = environment.CaptureAvailableFilms();
        var isRaster = environment.IsRaster();
        var photoMasks = workingSettings.LocalMasks.Copy();
        var initialUiState = AgentV25ParameterMapper.SnapshotUIState(workingSettings, workingFilmId);
        var steps = new List<DarkroomStepTrace>();
        var allClampedOrScrubbed = new List<string>();
        var preservedAnyMasks = false;

        try
        {
            var (previewJpeg, currentScopes) = await environment.RenderAndDiagnoseAsync(
                workingSettings, workingFilmId, activeAnchors, cancellationToken).ConfigureAwait(false);

            var totalStepLimit = boundedMaxSteps + MaxConvergencePasses;
            var convergenceUsed = 0;

            for (var step = 1; step <= totalStepLimit; step++)
            {
                cancellationToken.ThrowIfCancellationRequested();
                var isConvergence = step > boundedMaxSteps;
                if (isConvergence)
                {
                    if (convergenceUsed >= MaxConvergencePasses || !currentScopes.HasRemainingAnomaly)
                        break;
                    convergenceUsed++;
                }

                var currentUiState = AgentV25ParameterMapper.SnapshotUIState(workingSettings, workingFilmId);
                var netDiff = ComputeNetDiff(initialUiState, currentUiState, photoMasks, workingSettings.LocalMasks);
                var planRequest = new AgentVlmPlanRequest(
                    userGoal, step, boundedMaxSteps, isConvergence, previewJpeg, currentScopes,
                    currentUiState, netDiff, workingSettings.IsHDREditing, effectiveConfig, apiKey,
                    activeAnchors, skillProfile, customSkillMarkdown);

                var plan = await vlmClient.PlanNextStepAsync(planRequest, cancellationToken).ConfigureAwait(false);
                cancellationToken.ThrowIfCancellationRequested();

                // 规则 8：多步计划中每一步看到上一步留下的最新蒙版 workingSettings.LocalMasks。
                var (report, clampedThisStep, maskRefusalNotice, maskRes) = Sanitize(plan, currentUiState, workingSettings.LocalMasks, workingSettings.IsHDREditing);
                allClampedOrScrubbed.AddRange(clampedThisStep);

                var hadMasksBefore = !workingSettings.LocalMasks.IsDefault;
                var jumpCheck = AgentV25ParameterMapper.CheckLargeJump(report.SanitizedChanges, plan.Mode, workingSettings);
                if (jumpCheck.RequiresConfirmation)
                {
                    var confirmed = confirmLargeJumpAsync != null &&
                                    await confirmLargeJumpAsync(jumpCheck).ConfigureAwait(false);
                    if (!confirmed)
                    {
                        var traceDenied = new DarkroomStepTrace(
                            step, isConvergence, plan.Reasoning, plan.Mode,
                            new Dictionary<string, object?>(), clampedThisStep, hadMasksBefore, currentScopes, maskRefusalNotice);
                        steps.Add(traceDenied);
                        onStepCompleted?.Invoke(traceDenied);
                        var deniedUi = AgentV25ParameterMapper.SnapshotUIState(workingSettings, workingFilmId);
                        return new DarkroomAgentRunResult(
                            false, zeroWritePreview, true, "Large parameter jump rejected by guardrail.", steps,
                            deniedUi, ComputeNetDiff(initialUiState, deniedUi, photoMasks, workingSettings.LocalMasks),
                            allClampedOrScrubbed.Distinct(StringComparer.Ordinal).ToList(),
                            preservedAnyMasks || hadMasksBefore, workingSettings, workingFilmId, photoMasks);
                    }
                }

                var hasMaskChanges = !maskRes.IsRefused && maskRes.HasChanges && maskRes.Stack != null;
                var preserveMasksOnReplace = string.Equals(plan.Mode, "replace", StringComparison.OrdinalIgnoreCase) &&
                                             hadMasksBefore && !hasMaskChanges;
                if (preserveMasksOnReplace) preservedAnyMasks = true;
                var masksBeforeStep = workingSettings.LocalMasks;
                var leftOut = new List<string>();

                if (report.SanitizedChanges.Count > 0 || hasMaskChanges)
                {
                    AgentV25ParameterMapper.ApplyChanges(
                        report.SanitizedChanges,
                        workingSettings,
                        ref workingFilmId,
                        films: availableFilms,
                        mode: plan.Mode,
                        units: "ui",
                        disambiguateDiffTargets: false,
                        preResolvedMasks: hasMaskChanges ? maskRes.Stack : null,
                        leftOut: leftOut,
                        isRaster: isRaster);
                    clampedThisStep.AddRange(leftOut);
                    allClampedOrScrubbed.AddRange(leftOut);
                }

                if (hadMasksBefore && !workingSettings.LocalMasks.IsDefault && !hasMaskChanges)
                {
                    preservedAnyMasks = true;
                }

                (previewJpeg, currentScopes) = await environment.RenderAndDiagnoseAsync(
                    workingSettings, workingFilmId, activeAnchors, cancellationToken).ConfigureAwait(false);

                var stepApplied = new Dictionary<string, object?>(report.SanitizedChanges, StringComparer.Ordinal);
                foreach (var field in leftOut) stepApplied.Remove(field);
                if (hasMaskChanges)
                    stepApplied["local.masks"] = AgentV25ParameterMapper.SummarizeMaskChanges(masksBeforeStep, workingSettings.LocalMasks);
                var trace = new DarkroomStepTrace(
                    step,
                    isConvergence,
                    plan.Reasoning,
                    plan.Mode,
                    stepApplied,
                    clampedThisStep,
                    preservedAnyMasks,
                    currentScopes,
                    maskRefusalNotice);
                steps.Add(trace);
                onStepCompleted?.Invoke(trace);

                if (plan.Done && !currentScopes.HasRemainingAnomaly)
                    break;
                if (step >= boundedMaxSteps && !currentScopes.HasRemainingAnomaly)
                    break;
            }

            // 最后一次渲染期间停下的计划也不能再给出方案。
            cancellationToken.ThrowIfCancellationRequested();
            var finalUiState = AgentV25ParameterMapper.SnapshotUIState(workingSettings, workingFilmId);
            var finalNetDiff = ComputeNetDiff(initialUiState, finalUiState, photoMasks, workingSettings.LocalMasks);

            if (!zeroWritePreview && finalNetDiff.Count > 0)
            {
                await environment.CommitSettingsAsync(
                    workingSettings,
                    workingFilmId,
                    finalNetDiff,
                    string.IsNullOrWhiteSpace(userGoal) ? Loc.Text("暗房助手") : userGoal,
                    cancellationToken).ConfigureAwait(false);
            }

            return new DarkroomAgentRunResult(
                Succeeded: true,
                ZeroWritePreview: zeroWritePreview,
                CancelledByUser: false,
                FailureReason: null,
                Steps: steps,
                FinalUiState: finalUiState,
                NetDiff: finalNetDiff,
                AllClampedOrScrubbedFields: allClampedOrScrubbed.Distinct(StringComparer.Ordinal).ToList(),
                PreservedExistingMasks: preservedAnyMasks,
                FinalSettings: workingSettings,
                FinalFilmId: workingFilmId,
                BaseMasks: photoMasks);
        }
        catch (OperationCanceledException)
        {
            var finalUi = AgentV25ParameterMapper.SnapshotUIState(workingSettings, workingFilmId);
            return new DarkroomAgentRunResult(
                Succeeded: false,
                ZeroWritePreview: zeroWritePreview,
                CancelledByUser: true,
                FailureReason: "Cancelled by user.",
                Steps: steps,
                FinalUiState: finalUi,
                NetDiff: ComputeNetDiff(initialUiState, finalUi, photoMasks, workingSettings.LocalMasks),
                AllClampedOrScrubbedFields: allClampedOrScrubbed.Distinct(StringComparer.Ordinal).ToList(),
                PreservedExistingMasks: preservedAnyMasks,
                FinalSettings: workingSettings,
                FinalFilmId: workingFilmId,
                BaseMasks: photoMasks);
        }
    }

    // 统一经 lutools 核心合并蒙版；接受不了时只跳过蒙版部分，并把本地化原因显示给用户。
    private static (AgentClampSanitizeReport Report, List<string> Refused, string? MaskRefusalNotice, AgentMaskEditResolution MaskResolution) Sanitize(
        AgentVlmPlannerResponse plan, IReadOnlyDictionary<string, object?> uiState, LocalMaskStackSettings workingMasks, bool isHdr)
    {
        var maskRes = AgentV25ParameterMapper.ResolveMaskEdit(plan.Changes, workingMasks, isHdr);
        var report = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(
            maskRes.Changes, plan.Mode, uiState, isHdr);
        string[] masks = maskRes.IsRefused ? ["local.masks"] : [];
        return (report, masks.Concat(report.ClampedFields).Concat(report.ScrubbedFields).Distinct(StringComparer.Ordinal).ToList(), maskRes.UiRefusal, maskRes);
    }

    public static Dictionary<string, object?> ComputeNetDiff(
        IReadOnlyDictionary<string, object?> initialUi,
        IReadOnlyDictionary<string, object?> currentUi) =>
        ComputeNetDiff(initialUi, currentUi, null, null);

    internal static Dictionary<string, object?> ComputeNetDiff(
        IReadOnlyDictionary<string, object?> initialUi,
        IReadOnlyDictionary<string, object?> currentUi,
        LocalMaskStackSettings? baseMasks,
        LocalMaskStackSettings? currentMasks)
    {
        var diff = new Dictionary<string, object?>(StringComparer.Ordinal);
        foreach (var (key, currVal) in currentUi)
        {
            if (!key.Contains('.', StringComparison.Ordinal))
                continue;
            if (key == "local.masks" && baseMasks != null && currentMasks != null)
            {
                if (AgentV25ParameterMapper.DiffMaskEditList(baseMasks, currentMasks) is { } maskEdit)
                    diff[key] = maskEdit;
                continue;
            }
            if (!initialUi.TryGetValue(key, out var initVal))
            {
                if (currVal != null) diff[key] = currVal;
                continue;
            }
            // 颗粒画幅 "135"、"120" 是名称不是数量，不能相减。
            if (currVal is not string &&
                AgentV25ParameterMapper.TryGetFiniteDouble(initVal, out var iNum) &&
                AgentV25ParameterMapper.TryGetFiniteDouble(currVal, out var cNum))
            {
                var delta = Math.Round(cNum - iNum, 4);
                if (Math.Abs(delta) > 1e-6)
                    diff[key] = delta;
            }
            else if (!string.Equals(
                System.Text.Json.JsonSerializer.Serialize(initVal),
                System.Text.Json.JsonSerializer.Serialize(currVal),
                StringComparison.Ordinal))
            {
                diff[key] = currVal;
            }
        }
        return diff;
    }

    internal static ResolvedDarkroomProposal ResolveProposal(
        DarkroomAgentRunResult proposal,
        Adjustments currentSettings,
        string? currentFilmId,
        IReadOnlyList<FilmEntry>? films = null,
        DarkroomProposalResolutionCache? cache = null,
        bool isRaster = false) =>
        cache != null
            ? cache.Resolve(proposal, currentSettings, currentFilmId, films, isRaster)
            : DarkroomProposalResolutionCache.ResolveCore(proposal, currentSettings, currentFilmId, films, cachedMasks: null, onMasksMerged: null, isRaster: isRaster);
}

internal sealed class DarkroomProposalResolutionCache
{
    private DarkroomAgentRunResult? lastProposal;
    private AdjustmentSnapshot? lastSettings;
    private string? lastFilmId;
    private ResolvedDarkroomProposal? lastResolved;

    private (DarkroomAgentRunResult Proposal, LocalMaskStackSettings Live, bool Hdr) maskKey;
    private AgentMaskEditResolution? resolvedMasks;

    internal int ResolutionCount { get; private set; }
    internal int MaskDecodeCount { get; private set; }

    internal void Clear()
    {
        lastProposal = null;
        lastSettings = null;
        lastFilmId = null;
        lastResolved = null;
        maskKey = default;
        resolvedMasks = null;
    }

    internal ResolvedDarkroomProposal Resolve(
        DarkroomAgentRunResult proposal,
        Adjustments currentSettings,
        string? currentFilmId,
        IReadOnlyList<FilmEntry>? films = null,
        bool isRaster = false)
    {
        var snapshot = currentSettings.Capture();
        if (lastResolved != null &&
            ReferenceEquals(lastProposal, proposal) &&
            string.Equals(lastFilmId, currentFilmId, StringComparison.Ordinal) &&
            lastSettings != null && lastSettings.SameAs(snapshot))
        {
            return lastResolved;
        }

        ResolutionCount++;
        var live = currentSettings.LocalMasks;
        var reusable = resolvedMasks != null && ReferenceEquals(maskKey.Proposal, proposal) &&
            maskKey.Hdr == currentSettings.IsHDREditing && maskKey.Live.Equals(live);
        var resolved = ResolveCore(proposal, currentSettings, currentFilmId, films, reusable ? resolvedMasks : null, merged =>
        {
            if (merged.Stack != null) MaskDecodeCount++;
            maskKey = (proposal, live, currentSettings.IsHDREditing);
            resolvedMasks = merged;
        }, isRaster);

        lastProposal = proposal;
        lastSettings = snapshot;
        lastFilmId = currentFilmId;
        lastResolved = resolved;
        return resolved;
    }

    internal static ResolvedDarkroomProposal ResolveCore(
        DarkroomAgentRunResult proposal,
        Adjustments currentSettings,
        string? currentFilmId,
        IReadOnlyList<FilmEntry>? films,
        AgentMaskEditResolution? cachedMasks,
        Action<AgentMaskEditResolution>? onMasksMerged,
        bool isRaster = false)
    {
        // 蒙版部分并到照片现在的蒙版上：用户在方案生成后改过的图层由核心拒绝，没点名的图层原样保留。
        // 拖滑块不改蒙版，沿用上次的合并结果，不重复解压图像蒙版。
        var masks = cachedMasks;
        if (masks == null)
        {
            masks = AgentV25ParameterMapper.ResolveMaskEdit(
                proposal.NetDiff, currentSettings.LocalMasks, currentSettings.IsHDREditing, proposal.BaseMasks ?? new LocalMaskStackSettings());
            if (masks.HadMaskPart) onMasksMerged?.Invoke(masks);
        }

        var preview = currentSettings.Capture().Restore();
        if (currentSettings.AsShot is { } wb)
            preview.ResolveWhiteBalance(wb);
        var previewFilmId = currentFilmId;
        if (masks.Changes.Count > 0)
        {
            AgentV25ParameterMapper.ApplyChanges(
                masks.Changes, preview, ref previewFilmId, films: films,
                mode: "diff", units: "ui", disambiguateDiffTargets: false, isNetDiff: true, isRaster: isRaster);
        }
        if (!masks.IsRefused && masks.HasChanges && masks.Stack != null)
            preview.LocalMasks = masks.Stack.Copy();

        return new ResolvedDarkroomProposal(
            masks.IsRefused ? masks.Changes : proposal.NetDiff, preview, previewFilmId, masks.IsRefused ? masks.Reason : null);
    }
}

public sealed partial class DarkroomAgentOrchestrator
{
    private static DarkroomAgentRunResult BuildAbortedResult(
        Adjustments settings,
        string? filmId,
        bool zeroWritePreview,
        bool cancelled,
        string reason)
    {
        var ui = AgentV25ParameterMapper.SnapshotUIState(settings, filmId);
        return new DarkroomAgentRunResult(
            Succeeded: false,
            ZeroWritePreview: zeroWritePreview,
            CancelledByUser: cancelled,
            FailureReason: reason,
            Steps: [],
            FinalUiState: ui,
            NetDiff: new Dictionary<string, object?>(),
            AllClampedOrScrubbedFields: [],
            PreservedExistingMasks: false,
            FinalSettings: settings,
            FinalFilmId: filmId);
    }
}
