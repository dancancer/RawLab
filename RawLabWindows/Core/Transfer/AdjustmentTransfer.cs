using System.Text.Json;
using F = RawLab.Windows.AdjustmentField;
using static RawLab.Windows.AdjustmentPayload;

namespace RawLab.Windows;

public enum AdjustmentTransferNotice
{
    IgnoredRawDenoise,
    IgnoredPostRGBDenoise,
    IgnoredTargetDenoise,
    IgnoredRelativeWhiteBalance,
    RetainedTargetProcessingVersion
}

public static class AdjustmentTransferNoticeExtensions
{
    public static string FixtureId(this AdjustmentTransferNotice notice) => notice switch
    {
        AdjustmentTransferNotice.IgnoredRawDenoise => "ignored_raw_denoise",
        AdjustmentTransferNotice.IgnoredPostRGBDenoise => "ignored_post_rgb_denoise",
        AdjustmentTransferNotice.IgnoredTargetDenoise => "ignored_target_denoise",
        AdjustmentTransferNotice.IgnoredRelativeWhiteBalance => "ignored_relative_white_balance",
        AdjustmentTransferNotice.RetainedTargetProcessingVersion => "retained_target_processing_version",
        _ => throw new ArgumentOutOfRangeException(nameof(notice))
    };

    public static string PromptKey(this AdjustmentTransferNotice notice)=>notice switch
    {
        AdjustmentTransferNotice.IgnoredRawDenoise=>"已忽略旧版 RAW 降噪（FBDD）",
        AdjustmentTransferNotice.IgnoredPostRGBDenoise=>"已忽略渲染后 RGB 降噪",
        AdjustmentTransferNotice.IgnoredTargetDenoise=>"已忽略目标不支持的普通降噪设置",
        AdjustmentTransferNotice.IgnoredRelativeWhiteBalance=>"已忽略非 RAW 相对白平衡",
        _=>"处理版本与来源不同，已沿用当前照片的处理版本"
    };
}

public static class AdjustmentPasteNoticeDisplay
{
    public static bool ShowsInDialog(IReadOnlyList<AdjustmentTransferNotice> notices, bool hasPasteResults) =>
        hasPasteResults && notices != null && notices.Count > 0;
}

public enum AdjustmentTransferNoticeOrigin { Dialog, QuickPreset }

public readonly record struct AdjustmentTransferNoticeState(
    IReadOnlyList<AdjustmentTransferNotice> Notices,
    AdjustmentTransferNoticeOrigin Origin = AdjustmentTransferNoticeOrigin.QuickPreset,
    bool AwaitsSettledRender = false,
    long OpenRevision = 0,
    long EditRevision = 0)
{
    public static readonly AdjustmentTransferNoticeState Empty = new([]);

    public IReadOnlyList<AdjustmentTransferNotice> ActiveNotices => Notices ?? [];
    public bool HasNotices => ActiveNotices.Count > 0;
    public bool HasPendingRenderNotice => HasNotices && AwaitsSettledRender;

    public static AdjustmentTransferNoticeState Prepare(
        IReadOnlyList<AdjustmentTransferNotice> notices,
        AdjustmentTransferNoticeOrigin origin,
        bool appliedCurrentPhoto,
        long openRevision,
        long editRevision)
    {
        if (origin == AdjustmentTransferNoticeOrigin.Dialog || notices == null || notices.Count == 0)
            return Empty;
        return new(notices.ToArray(), origin, appliedCurrentPhoto, openRevision, editRevision);
    }

    public AdjustmentTransferNoticeState Invalidate() => Empty;
    public AdjustmentTransferNoticeState DisposeDialog() =>
        Origin == AdjustmentTransferNoticeOrigin.Dialog ? Empty : this;
    public AdjustmentTransferNoticeState DisposeQuickPreset() =>
        Origin == AdjustmentTransferNoticeOrigin.QuickPreset ? Empty : this;
    public AdjustmentTransferNoticeState AfterSourceChange() => Empty;
    public AdjustmentTransferNoticeState AfterUserEdit() => Empty;

    public (AdjustmentTransferNoticeState NextState, IReadOnlyList<AdjustmentTransferNotice> ConsumedNotices) DeliverRender(
        long frameOpenRevision,
        long currentEditRevision,
        bool isSettledFrame)
    {
        if (!HasPendingRenderNotice) return (this, []);
        if (frameOpenRevision != OpenRevision || currentEditRevision != EditRevision) return (Empty, []);
        if (!isSettledFrame) return (this, ActiveNotices);
        return (Empty, ActiveNotices);
    }
}

public readonly record struct AdjustmentTransferBannerAction(
    AdjustmentTransferNoticeBannerState NextState,
    Func<string>? StatusToApply,
    bool ClearStatusToEmpty);

public readonly record struct AdjustmentTransferNoticeBannerState(
    AdjustmentTransferNoticeState Pending,
    Func<string>? ActiveBanner,
    AdjustmentTransferNoticeOrigin? ActiveBannerOrigin,
    Func<string>? LastPreviewStatus)
{
    public static readonly AdjustmentTransferNoticeBannerState Empty = new(AdjustmentTransferNoticeState.Empty, null, null, null);

    public AdjustmentTransferBannerAction Clear(Func<string>? currentLocalizedStatus)
    {
        var banner = ActiveBanner;
        var next = this with { ActiveBanner = null, ActiveBannerOrigin = null };
        if (banner == null || !ReferenceEquals(currentLocalizedStatus, banner))
            return new(next, null, false);
        return LastPreviewStatus != null ? new(next, LastPreviewStatus, false) : new(next, null, true);
    }

    public AdjustmentTransferBannerAction BeginPrepare(Func<string>? currentLocalizedStatus) =>
        (this with { Pending = Pending.Invalidate() }).Clear(currentLocalizedStatus);

    public AdjustmentTransferBannerAction Invalidate(Func<string>? currentLocalizedStatus) =>
        (this with { Pending = Pending.Invalidate() }).Clear(currentLocalizedStatus);

    public AdjustmentTransferBannerAction DisposeDialog(Func<string>? currentLocalizedStatus)
    {
        var hadDialogOrigin = ActiveBannerOrigin == AdjustmentTransferNoticeOrigin.Dialog ||
                              Pending.Origin == AdjustmentTransferNoticeOrigin.Dialog && Pending.HasNotices;
        var next = this with { Pending = Pending.DisposeDialog() };
        return hadDialogOrigin ? next.Clear(currentLocalizedStatus) : new(next, null, false);
    }

    public AdjustmentTransferBannerAction DisposeQuickPreset(Func<string>? currentLocalizedStatus)
    {
        var hadQuickPresetOrigin = ActiveBannerOrigin == AdjustmentTransferNoticeOrigin.QuickPreset ||
                                   Pending.Origin == AdjustmentTransferNoticeOrigin.QuickPreset && Pending.HasNotices;
        var next = this with { Pending = Pending.DisposeQuickPreset() };
        return hadQuickPresetOrigin ? next.Clear(currentLocalizedStatus) : new(next, null, false);
    }

    public AdjustmentTransferBannerAction AfterSourceChange() => new(Empty, null, false);

    public AdjustmentTransferBannerAction AfterUserEdit(Func<string>? currentLocalizedStatus) =>
        (this with { Pending = Pending.AfterUserEdit() }).Clear(currentLocalizedStatus);

    public AdjustmentTransferNoticeBannerState AfterRenderFailure() =>
        this with { Pending = Pending.Invalidate(), ActiveBanner = null, ActiveBannerOrigin = null };

    public AdjustmentTransferBannerAction Show(
        IReadOnlyList<AdjustmentTransferNotice>? notices,
        AdjustmentTransferNoticeOrigin origin,
        bool appliedCurrentPhoto,
        long openRevision,
        long editRevision,
        Func<string>? currentLocalizedStatus,
        Func<IReadOnlyList<AdjustmentTransferNotice>, Func<string>> makeBannerStatus)
    {
        if (origin == AdjustmentTransferNoticeOrigin.Dialog || notices == null || notices.Count == 0)
            return Invalidate(currentLocalizedStatus);
        var visibleNotices = notices.ToArray();
        var nextPending = AdjustmentTransferNoticeState.Prepare(visibleNotices, origin, appliedCurrentPhoto, openRevision, editRevision);
        var bannerStatus = makeBannerStatus(visibleNotices);
        return new(new(nextPending, bannerStatus, origin, LastPreviewStatus), bannerStatus, false);
    }

    public (AdjustmentTransferNoticeBannerState NextState, Func<string> Status) DeliverRender(
        long frameOpenRevision,
        long currentEditRevision,
        bool isSettledFrame,
        Func<string> cleanPreviewStatus,
        Func<IReadOnlyList<AdjustmentTransferNotice>, Func<string>> makeCombinedStatus)
    {
        var (nextPending, notices) = Pending.DeliverRender(frameOpenRevision, currentEditRevision, isSettledFrame);
        if (notices.Count > 0)
        {
            var status = makeCombinedStatus(notices);
            return (new(nextPending, status, Pending.Origin, cleanPreviewStatus), status);
        }
        return (new(nextPending, null, null, cleanPreviewStatus), cleanPreviewStatus);
    }
}

public sealed record AdjustmentTransferContext(string Identifier,bool IsRaw,
    IReadOnlySet<string>? AvailableLookIDs=null,int DefaultExposureMode=3,bool HasUncommittedDraft=false,Action<LensSettings>? ValidateLens=null,
    (double Temperature,double Tint)? CameraWhiteBalance=null, bool IsProRAW=false, bool SupportsCameraHDR=false,
    Action<Adjustments>? ValidateHDRCamera=null,Action<AdjustmentTransferNotice>? OnTransferNotice=null,
    string? HdrLooksDirectory = null, bool? AnalogAvailable = null, CaptureSharpeningSettings? BaselineCaptureSharpening = null)
{
    internal bool AnalogEnabled => AnalogAvailable ?? AnalogBridge.IsAvailable;
    internal bool SupportsHDRCameraDevelopment => IsRaw && SupportsCameraHDR && !IsProRAW;
}

public static class AdjustmentTransfer
{
    public static AdjustmentPayload PreviewCapture(AdjustmentScope scope, SavedEdit snapshot, SavedEdit committed, AdjustmentTransferContext context)
    {
        var live = AdjustmentTransferValues.Values(snapshot, context);
        var saved = AdjustmentTransferValues.Values(committed, context);
        if (!snapshot.Identity.SameFile(committed.Identity) || snapshot.Settings.Processing != committed.Settings.Processing ||
            snapshot.Settings.EffectiveRawDetail != committed.Settings.EffectiveRawDetail ||
            snapshot.Settings.EffectiveCaptureSharpening != committed.Settings.EffectiveCaptureSharpening ||
            snapshot.Settings.EffectiveInputProfile != committed.Settings.EffectiveInputProfile ||
            snapshot.Settings.HDR != committed.Settings.HDR || snapshot.Settings.AIDenoiseEnabled != committed.Settings.AIDenoiseEnabled ||
            snapshot.Settings.AIDenoiseMode != committed.Settings.AIDenoiseMode ||
            snapshot.Settings.HDRCameraAIEnabled != committed.Settings.HDRCameraAIEnabled ||
            snapshot.Settings.MasterRecipeSettingsVersion != committed.Settings.MasterRecipeSettingsVersion ||
            snapshot.Settings.RecipeOverlay != committed.Settings.RecipeOverlay ||
            live.Count != saved.Count || live.Any(pair => !saved.TryGetValue(pair.Key, out var value) || !Same(pair.Value, value)))
            throw new AdjustmentTransferException(AdjustmentFailure.Draft);
        return Capture(scope, committed, context);
    }

    internal static AdjustmentRecipeContext? Recipe(AdjustmentSnapshot s)
    {
        s = s.Normalized();
        if (s.MasterRecipeID is not { } id) return null;
        var overlay = s.IsOverlayRecipeActive ? s.RecipeOverlay!.Normalized() : null;
        var version = overlay != null ? Math.Max(s.MasterRecipeSettingsVersion, 6) : Math.Min(s.MasterRecipeSettingsVersion, 5);
        return new(id, s.Values[(int)Parameter.Strength], version, overlay);
    }
    public static AdjustmentPayload Capture(AdjustmentScope scope,SavedEdit edit,AdjustmentTransferContext context)
    {
        var payload = CaptureCore(scope, edit, context);
        return context.AnalogEnabled ? payload : payload.WithoutAnalog();
    }
    private static AdjustmentPayload CaptureCore(AdjustmentScope scope,SavedEdit edit,AdjustmentTransferContext context)
    {
        if(context.HasUncommittedDraft) throw new AdjustmentTransferException(AdjustmentFailure.Draft);
        if (edit.Settings.HDR is { Mode: HDRMode.Hdr })
        {
            ValidateHDRContext(edit,context,"hdr.camera_raw");
            return HDRAdjustmentTransfer.Capture(scope, edit, context);
        }
        if(edit.Settings.AIDenoiseEnabled && scope.Kind is "all" or "modified")
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"AI denoise has no transfer field");
        LocalMaskStackSettings? capturedMasks = null;
        if (scope.IncludeMasks)
        {
            var srcMasks = edit.Settings.LocalMasks?.Copy() ?? new LocalMaskStackSettings();
            srcMasks.Validate();
            if (scope.Kind != "modified" || !srcMasks.IsDefault)
                capturedMasks = srcMasks;
        }
        SpotHealSettings? capturedHeal = null;
        if (scope.IncludeHeal)
        {
            var srcHeal = edit.Settings.SpotHeal?.Copy() ?? new SpotHealSettings();
            srcHeal.Validate();
            if (scope.Kind != "modified" || !srcHeal.IsDefault)
                capturedHeal = srcHeal;
        }
        CaptureSharpeningSettings? capturedCaptureSharpening = null;
        if (scope.IncludeCaptureSharpening && context.IsRaw && !PhotoInput.IsX3f(edit.Identity.Path) && edit.Settings.Processing.SupportsRawFrontEndV4)
        {
            var srcCs = edit.Settings.EffectiveCaptureSharpening;
            srcCs.Validate();
            if (scope.Kind != "modified" || !EditorAdjustmentRules.IsCaptureSharpeningBaseline(srcCs, context.BaselineCaptureSharpening))
                capturedCaptureSharpening = srcCs;
        }
        var values=AdjustmentTransferValues.Values(edit,context);
        var baselineWavelet = DenoiseSettings.Baseline(
            edit.Settings.Processing.Version,
            context.IsRaw,
            PhotoInput.IsX3f(edit.Identity.Path),
            edit.Settings.HDR is { Mode: HDRMode.Hdr });
        var currentWavelet = edit.Settings.Denoise ?? DenoiseSettings.LegacyDefault;
        var stripBaselineWavelet = scope.Kind == "modified" && baselineWavelet != DenoiseSettings.LegacyDefault && currentWavelet == baselineWavelet;
        var injectOffWavelet = scope.Kind == "modified" && baselineWavelet != DenoiseSettings.LegacyDefault && currentWavelet == DenoiseSettings.LegacyDefault;
        if (Native.IsNativeLibraryAvailable() && (scope.Kind != "custom" || (scope.Fields?.Count ?? 0) > 0 || scope.IncludeMasks || scope.IncludeHeal))
        {
            if (scope.Kind is not ("all" or "modified" or "custom"))
                throw new AdjustmentTransferException(AdjustmentFailure.InvalidPayload, "scope");
            if (scope.Kind == "custom" && scope.Fields == null)
                throw new AdjustmentTransferException(AdjustmentFailure.EmptyScope);
            var recipe = Recipe(edit.Settings);
            var req = new Dictionary<string, object?>
            {
                ["is_hdr"] = false,
                ["is_raw"] = context.IsRaw,
                ["identifier"] = context.Identifier,
                ["processing_version"] = edit.Settings.Processing.Version,
                ["scope"] = scope.Kind,
                ["fields"] = scope.Fields?.Select(f => f.ID()).ToArray(),
                ["include_masks"] = scope.IncludeMasks,
                ["include_heal"] = scope.IncludeHeal,
                ["local_masks"] = scope.IncludeMasks ? (edit.Settings.LocalMasks?.NormalizedOrNull() ?? new LocalMaskStackSettings()) : null,
                ["spot_heal"] = scope.IncludeHeal ? (edit.Settings.SpotHeal?.NormalizedOrNull() ?? new SpotHealSettings()) : null,
                ["recipe"] = recipe == null ? null : AdjustmentPayload.SerializeRecipeContext(recipe),
                ["values"] = values.ToDictionary(p => p.Key.ID(), p => p.Value)
            };
            Native.DcpBlob outBlob = default, errBlob = default;
            var st = Native.sony2fuji_transfer_capture_json(JsonSerializer.Serialize(req), ref outBlob, ref errBlob);
            var payloadJson = Native.ConsumeBlobUtf8(ref outBlob);
            if (st != 0)
            {
                var (reason, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
                var mapped = NativeDomainHelpers.MapTransferException(reason, message);
                if (mapped.Failure == AdjustmentFailure.EmptyScope && (capturedCaptureSharpening != null || injectOffWavelet))
                {
                    var injected = injectOffWavelet
                        ? new Dictionary<AdjustmentField, JsonElement> { [F.WaveletDenoise] = values[F.WaveletDenoise] }
                        : new Dictionary<AdjustmentField, JsonElement>();
                    return new AdjustmentPayload(
                        new AdjustmentSource(context.Identifier, context.IsRaw, edit.Settings.Processing.Version, recipe),
                        injected,
                        captureSharpening: capturedCaptureSharpening);
                }
                throw mapped;
            }
            _ = Native.ConsumeBlobUtf8(ref errBlob);
            var parsed = AdjustmentPayload.Parse(payloadJson).WithCaptureSharpening(capturedCaptureSharpening);
            if (stripBaselineWavelet && parsed.Values.ContainsKey(F.WaveletDenoise))
            {
                if (parsed.Values.Count == 1 && parsed.LocalMasks == null && parsed.SpotHeal == null && parsed.CaptureSharpening == null)
                    throw new AdjustmentTransferException(AdjustmentFailure.EmptyScope, "No modified fields");
                parsed = parsed.WithoutField(F.WaveletDenoise);
            }
            else if (injectOffWavelet && !parsed.Values.ContainsKey(F.WaveletDenoise))
            {
                parsed = parsed.WithField(F.WaveletDenoise, values[F.WaveletDenoise]);
            }
            return parsed;
        }
        var defaults=new Adjustments {ExposureMode=context.IsRaw ? context.DefaultExposureMode : 2, Denoise=baselineWavelet};
        var neutral=AdjustmentTransferValues.Values(new(edit.Identity,defaults.Capture(),null),context);
        var fields=scope.Kind switch {
            "all"=>AdjustmentFields.All.ToHashSet(),
            "modified"=>AdjustmentFields.Common.Where(f=>!(context.IsRaw && f==F.ExposureMode &&
                Text(values[f]) is "preview" or "preview_display" &&
                Text(neutral[f]) is "preview" or "preview_display") && !Same(values[f],neutral[f])).ToHashSet(),
            "custom"=>scope.Fields ?? throw new AdjustmentTransferException(AdjustmentFailure.EmptyScope),
            _=>throw new AdjustmentTransferException(AdjustmentFailure.InvalidPayload,"scope")
        };
        return new(new(context.Identifier,context.IsRaw,edit.Settings.Processing.Version,Recipe(edit.Settings)),
            values.Where(p=>fields.Contains(p.Key)).ToDictionary(p=>p.Key,p=>p.Value),
            localMasks: capturedMasks,
            spotHeal: capturedHeal,
            captureSharpening: capturedCaptureSharpening);
    }
    public static SavedEdit Prepare(AdjustmentPayload payload,SavedEdit target,AdjustmentTransferContext context)
    {
        if(!context.AnalogEnabled) payload=payload.WithoutAnalog();
        try { return PrepareChecked(payload,target,context); }
        catch(AdjustmentTransferException) {throw;}
        catch(Exception error) when(error is ArgumentException or System.IO.InvalidDataException) {
            throw new AdjustmentTransferException(AdjustmentFailure.Unrepresentable,error.Message);
        }
    }
    private static SavedEdit PrepareChecked(AdjustmentPayload p,SavedEdit target,AdjustmentTransferContext context)
    {
        if(context.HasUncommittedDraft) throw new AdjustmentTransferException(AdjustmentFailure.Draft);
        p.Validate();
        if (target.Settings.HDR is { Mode: HDRMode.Hdr })
        {
            if (p.LocalMasks != null || p.SpotHeal != null)
                throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, p.LocalMasks != null ? "local_masks" : "spot_heal");
            ValidateHDRContext(target,context,"hdr.target");
            var candidate = HDRAdjustmentTransfer.Prepare(p, target, context.SupportsHDRCameraDevelopment, context.HdrLooksDirectory);
            if (p.Fields.Contains(F.HdrCameraDevelopment)) {
                var validate = context.ValidateHDRCamera ?? throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"hdr.camera_development");
                validate(candidate.Settings.Restore());
            }
            return candidate;
        }
        if (Native.IsNativeLibraryAvailable() && p.HasNativeValidatableFields)
            return PrepareCheckedNative(p, target, context);
        return PrepareCheckedLocal(p, target, context);
    }

    private static SavedEdit PrepareCheckedNative(AdjustmentPayload p, SavedEdit target, AdjustmentTransferContext context)
    {
        var storedTarget = target;
        _ = storedTarget.Settings.Restore();
        target = target with { Settings = target.Settings.Normalized() };
        var targetRecipe = Recipe(target.Settings);
        var originalValues = AdjustmentTransferValues.Values(target, context);
        var targetDoc = new Dictionary<string, object?>
        {
            ["kind"] = context.IsRaw ? "sdr_raw" : "sdr_raster",
            ["platform"] = "windows",
            ["processing_version"] = storedTarget.Settings.Processing.Version,
            ["has_uncommitted_draft"] = context.HasUncommittedDraft,
            ["supports_raw_denoise"] = false,
            ["supports_ai_denoise"] = true,
            ["ai_denoise_enabled"] = target.Settings.AIDenoiseEnabled,
            ["lens_valid"] = true,
            ["available_looks"] = context.AvailableLookIDs?.ToArray(),
            ["as_shot_wb"] = context.CameraWhiteBalance is { } wb
                ? new[] { wb.Temperature, wb.Tint }
                : (target.Settings.AsShotTemperature is { } asTemp && target.Settings.AsShotTint is { } asTint &&
                   double.IsFinite(asTemp) && double.IsFinite(asTint) &&
                   asTemp is >= 2000 and <= 50000 && asTint is >= -150 and <= 150)
                    ? new[] { asTemp, asTint }
                    : null,
            ["seed_payload"] = targetRecipe == null ? null : new
            {
                payload_version = 1,
                scope_version = 1,
                source = new
                {
                    identifier = "target:" + target.Identity.Path,
                    is_raw = context.IsRaw,
                    processing_version = storedTarget.Settings.Processing.Version,
                    recipe = AdjustmentPayload.SerializeRecipeContext(targetRecipe)
                },
                values = originalValues.ToDictionary(pair => pair.Key.ID(), pair => pair.Value)
            },
            ["values"] = originalValues.ToDictionary(pair => pair.Key.ID(), pair => pair.Value),
            ["local_masks"] = storedTarget.Settings.LocalMasks?.NormalizedOrNull(),
            ["spot_heal"] = storedTarget.Settings.SpotHeal?.NormalizedOrNull()
        };
        Native.DcpBlob outBlob = default, errBlob = default;
        var st = Native.sony2fuji_transfer_prepare_json(p.ToNativeTransferJson(), JsonSerializer.Serialize(targetDoc), ref outBlob, ref errBlob);
        var resJson = Native.ConsumeBlobUtf8(ref outBlob);
        if (st != 0)
        {
            var (reason, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
            throw NativeDomainHelpers.MapTransferException(reason, message);
        }
        _ = Native.ConsumeBlobUtf8(ref errBlob);

        using var doc = JsonDocument.Parse(resJson);
        var root = doc.RootElement;
        if (root.TryGetProperty("notices", out var noticesEl) && noticesEl.ValueKind == JsonValueKind.Array)
        {
            foreach (var n in noticesEl.EnumerateArray())
            {
                switch (n.GetString())
                {
                    case "ignored_raw_denoise": context.OnTransferNotice?.Invoke(AdjustmentTransferNotice.IgnoredRawDenoise); break;
                    case "ignored_post_rgb_denoise": context.OnTransferNotice?.Invoke(AdjustmentTransferNotice.IgnoredPostRGBDenoise); break;
                    case "ignored_target_denoise": context.OnTransferNotice?.Invoke(AdjustmentTransferNotice.IgnoredTargetDenoise); break;
                    case "ignored_relative_white_balance": context.OnTransferNotice?.Invoke(AdjustmentTransferNotice.IgnoredRelativeWhiteBalance); break;
                    case "retained_target_processing_version": context.OnTransferNotice?.Invoke(AdjustmentTransferNotice.RetainedTargetProcessingVersion); break;
                }
            }
        }

        if (root.TryGetProperty("status", out var statusEl) && statusEl.GetString() == "unchanged" &&
            (p.CaptureSharpening == null || !context.IsRaw || PhotoInput.IsX3f(storedTarget.Identity.Path) || !storedTarget.Settings.Processing.SupportsRawFrontEndV4 ||
             p.CaptureSharpening == storedTarget.Settings.EffectiveCaptureSharpening))
            return storedTarget;

        return ApplyNativeStateToSdrTarget(p, storedTarget, context);
    }

    private static SavedEdit ApplyNativeStateToSdrTarget(
        AdjustmentPayload sourcePayload,
        SavedEdit storedTarget,
        AdjustmentTransferContext context)
    {
        var suppressedContext = context with { OnTransferNotice = null };
        return PrepareCheckedLocal(sourcePayload, storedTarget, suppressedContext);
    }

    private static SavedEdit PrepareCheckedLocal(AdjustmentPayload p, SavedEdit target, AdjustmentTransferContext context)
    {
        if(p.Source.IsHDR) {
            if(p.Fields.Any(field=>field.IsHDRRelative()))throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"hdr.relative_white_balance");
            if(p.Fields.Overlaps(AdjustmentFields.HDRTone) || p.Fields.Overlaps(AdjustmentFields.HDRV9ToneExtensions))throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"hdr.tone");
            if(p.Fields.Overlaps(AdjustmentFields.HDRColor) || p.Fields.Overlaps(AdjustmentFields.HDRV9ColorExtensions))throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"hdr.color");
            if(p.Fields.Overlaps(AdjustmentFields.HDRRendition))throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"hdr.rendition");
            if(p.Fields.Overlaps(AdjustmentFields.HDREffects))throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"hdr.effects");
            if(p.Fields.Overlaps(AdjustmentFields.HDRDetail))throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"hdr.detail");
            if(p.Fields.Contains(F.HdrLook))throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"hdr.look");
            if(p.Fields.Contains(F.HdrCameraDevelopment))throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"hdr.camera_development");
            p=new(p.Source with {HdrProcessingVersion=null},p.Values.ToDictionary(pair=>pair.Key,pair=>pair.Value));
        }
        var storedTarget=target;
        _ = storedTarget.Settings.Restore();
        target = target with { Settings = target.Settings.Normalized() };
        if(p.Source.ProcessingVersion!=storedTarget.Settings.Processing.Version) context.OnTransferNotice?.Invoke(AdjustmentTransferNotice.RetainedTargetProcessingVersion);
        if(context.IsRaw && context.CameraWhiteBalance is {} calibration) {
            var calibrated=target.Settings.Restore();calibrated.ResolveWhiteBalance(calibration);target=target with {Settings=calibrated.Capture()};
        }
        var s=target.Settings.Copy();var look=target.Look;
        var before=EffectiveNumbers(s);var original=AdjustmentTransferValues.Values(target,context);var fullRecipe=false;
        if(p[F.Look] is {} reference) {
            var kind=Text(reference.GetProperty("kind"))!;var id=Text(reference.GetProperty("id"));
            var lookup=kind switch {"recipe_lut" or "recipe"=>"recipe:"+id,"managed"=>id!,_=>kind+":"+id};
            if(kind!="neutral" && context.AvailableLookIDs?.Contains(lookup)!=true) throw new AdjustmentTransferException(AdjustmentFailure.MissingLook,lookup);
            var recipeVersion=p.Source.Recipe?.SettingsVersion ?? 3;
            fullRecipe=kind=="recipe" && (recipeVersion>=6
                ? p.Source.Recipe is { StacksBase: true } && p.Fields.IsSupersetOf(AdjustmentFields.DependenciesForRecipe(6))
                : p.Fields.IsSupersetOf(AdjustmentFields.DependenciesForRecipe(recipeVersion)));
            var isParametricV5=kind=="recipe" && recipeVersion>=5;
            s=s with {
                MasterRecipeID=fullRecipe ? id : null,
                MasterRecipeSettingsVersion=fullRecipe ? p.Source.Recipe!.SettingsVersion : 3,
                RecipeOverlay=fullRecipe && p.Source.Recipe is { StacksBase: true } ? p.Source.Recipe.RecipeOverlay!.Normalized() : null
            };
            look=fullRecipe ? "recipe:"+id : kind switch {"neutral"=>null,"recipe"=>isParametricV5 ? null : "recipe-lut:"+id,"recipe_lut"=>"recipe-lut:"+id,"builtin"=>"builtin:"+id,_=>id};
        }
        if(Number(p[F.Strength]) is {} strength) s=AdjustmentTransferValues.SetLogical(s,F.Strength,strength);
        var changed=s.MasterRecipeID!=target.Settings.MasterRecipeID || Scale(s)!=Scale(target.Settings) ||
            s.MasterRecipeSettingsVersion!=target.Settings.MasterRecipeSettingsVersion ||
            s.RecipeOverlay!=target.Settings.RecipeOverlay;
        var legacyToV6 = target.Settings.IsLegacyMasterRecipeActive && s.IsOverlayRecipeActive;
        var fields=AdjustmentTransferValues.NumericFields.Where(f=>f!=F.Strength).Concat(AdjustmentFields.All.Where(f=>f.HslIndex()!=null)).ToArray();
        float Expected(F field) {
            if(Number(p[field]) is not {} value)
                return legacyToV6 && field is F.Exposure or F.Highlights or F.Shadows ? 0f : before[field];
            if(!changed && context.IsRaw==p.Source.IsRaw && Recipe(target.Settings)==p.Source.Recipe && Same(p[field],original[field])) return before[field];
            return SourceRequest(value,field,p.Source.Recipe);
        }
        foreach(var field in fields) {
            if(Number(p[field]) is {} value) s=fullRecipe
                ? AdjustmentTransferValues.SetLogical(s,field,value) : AssignEffective(s,field,Expected(field),SourceEffective(value,field,p.Source.Recipe));
            else if(legacyToV6 && field is F.Exposure or F.Highlights or F.Shadows)
                s=AdjustmentTransferValues.SetLogical(s,field,0.0);
            else if(changed && EffectiveNumbers(s)[field]!=before[field]) s=AssignEffective(s,field,before[field],
                SourceEffective(AdjustmentTransferValues.Logical(target.Settings,field),field,Recipe(target.Settings)));
        }
        foreach(var field in fields) if(EffectiveNumbers(s)[field]!=Expected(field)) s=AssignEffective(s,field,Expected(field));
        s=AdjustmentTransferWB.Apply(p,target.Settings,s,context,fullRecipe,changed);
        if(Text(p[F.ExposureMode]) is {} mode && (p.Source.IsRaw || !context.IsRaw)) {
            var nextMode = !context.IsRaw ? 2
                : mode is "preview" or "preview_display"
                    ? (s.ExposureMode is 1 or 3 ? s.ExposureMode : 3)
                    : Array.IndexOf(new[]{"scene","preview","sensor","preview_display"},mode);
            s=s with {ExposureMode=nextMode};
        }
        s=AdjustmentTransferValues.ApplyObjects(p,s,context,fullRecipe);
        s=AdjustmentTransferRefinement.Apply(p,target.Settings,s,fullRecipe);
        if (p.LocalMasks != null) s = s with { LocalMasks = p.LocalMasks.NormalizedOrNull() };
        if (p.SpotHeal != null) s = s with { SpotHeal = p.SpotHeal.NormalizedOrNull() };
        if (p.CaptureSharpening is { } cs && context.IsRaw && !PhotoInput.IsX3f(target.Identity.Path) && s.Processing.SupportsRawFrontEndV4)
            s = s with { RawDetail = cs.Enabled ? null : false, CaptureSharpening = cs.RequiresSchemaV27 ? cs : null };
        foreach(var field in fields) if(EffectiveNumbers(s)[field]!=Expected(field)) throw new AdjustmentTransferException(AdjustmentFailure.Unrepresentable,field.ID());
        var result=new SavedEdit(target.Identity,s,look);
        var actual=AdjustmentTransferValues.Values(result,context);
        var masksUnchanged = Equals(s.LocalMasks, target.Settings.LocalMasks);
        var healUnchanged = Equals(s.SpotHeal, target.Settings.SpotHeal);
        var csUnchanged = s.EffectiveCaptureSharpening == target.Settings.EffectiveCaptureSharpening;
        return original.All(pair=>Same(pair.Value,actual[pair.Key])) &&
            s.MasterRecipeSettingsVersion==target.Settings.MasterRecipeSettingsVersion &&
            s.RecipeOverlay==target.Settings.RecipeOverlay &&
            masksUnchanged && healUnchanged && csUnchanged ? storedTarget : result;
    }

    private static void ValidateHDRContext(SavedEdit edit, AdjustmentTransferContext context, string field)
    {
        if ((context.IsRaw || PhotoInput.IsRaw(edit.Identity.Path)) && !context.SupportsCameraHDR && !context.IsProRAW)
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,field);
        var expectedVersion = context.IsProRAW ? HDRNative.ProRAWDecodeVersion : (int?)null;
        if (edit.Settings.ProRAWDecodeVersion != expectedVersion)
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"hdr.proraw_version");
    }
    internal static double Scale(AdjustmentSnapshot s)
    {
        s = s.Normalized();
        return s.MasterRecipeID==null ? 1 : s.Values[(int)Parameter.Strength];
    }
    public static IReadOnlyDictionary<F,float> EffectiveNumbers(AdjustmentSnapshot s)
    {
        var a=s.Restore();var r=a.Request("",null,0,null);
        var cal=a.RenderCalibration;var fo=a.RenderFilmOptics;var fx=a.RenderEffects;
        var result=new Dictionary<F,float> {[F.Strength]=(float)a[Parameter.Strength],[F.Exposure]=r.ExposureEv,[F.Contrast]=r.Contrast,
            [F.Highlights]=r.Highlights,[F.Shadows]=r.Shadows,[F.SCurve]=(float)Math.Clamp(a[Parameter.ToneCurve]*a.RefinementScale,-1,1),[F.Saturation]=r.Saturation,[F.Sharpening]=r.Sharpening,
            [F.BlackPoint]=(float)a.RenderToneControls.BlackPoint,[F.WhitePoint]=(float)a.RenderToneControls.WhitePoint,[F.Vibrance]=(float)a.RenderToneControls.Vibrance,
            [F.Clarity]=(float)a.RenderAtmosphere.Clarity,[F.Dehaze]=(float)a.RenderAtmosphere.Dehaze,[F.Texture]=(float)a.RenderAtmosphere.Texture,
            [F.CalibrationShadowTint]=(float)cal.ShadowTint,[F.CalibrationRedHue]=(float)cal.RedHue,[F.CalibrationRedSaturation]=(float)cal.RedSaturation,
            [F.CalibrationGreenHue]=(float)cal.GreenHue,[F.CalibrationGreenSaturation]=(float)cal.GreenSaturation,
            [F.CalibrationBlueHue]=(float)cal.BlueHue,[F.CalibrationBlueSaturation]=(float)cal.BlueSaturation,
            [F.HalationAmount]=(float)fo.HalationAmount,[F.BloomAmount]=(float)fo.BloomAmount,[F.GrainAmount]=(float)fx.GrainAmount};
        var hsl=a.RenderHsl.Values;
        foreach(var field in AdjustmentFields.All) if(field.HslIndex() is {} index) result[field]=(float)hsl[index];
        return result;
    }
    internal static float SourceRequest(double value,F field,AdjustmentRecipeContext? recipe)
        =>(float)SourceEffective(value,field,recipe);
    private static double SourceEffective(double value,F field,AdjustmentRecipeContext? recipe)
    {
        var scale=recipe?.Strength ?? 1;
        if(field.HslIndex()!=null) return Math.Clamp(value*(recipe?.SettingsVersion>=3 ? scale : 1),-100,100);
        if(recipe?.SettingsVersion>=4 && AdjustmentFields.RefinementScalars.Contains(field)) {
            var limit=field==F.SCurve ? 1.0 : 100.0;
            return Math.Clamp(value*scale,-limit,limit);
        }
        if(recipe?.SettingsVersion>=5 && AdjustmentFields.V5RefinementScalars.Contains(field)) {
            var lo=AdjustmentFields.V5UnsignedScalars.Contains(field) ? 0.0 : -100.0;
            return Math.Clamp(value*scale,lo,100.0);
        }
        if(recipe?.StacksBase == true && field is F.Exposure or F.Highlights or F.Shadows) return value;
        return field is F.Contrast or F.Saturation ? 1+(value-1)*scale : value*(AdjustmentTransferValues.Scaled.Contains(field) ? scale : 1);
    }
    private static AdjustmentSnapshot AssignEffective(AdjustmentSnapshot s,F field,float value,double? precise=null)
    {
        var isBaseOverlay = s.IsOverlayRecipeActive && field is F.Exposure or F.Highlights or F.Shadows;
        var scaled=!isBaseOverlay && (AdjustmentTransferValues.Scaled.Contains(field) || field.HslIndex()!=null && s.MasterRecipeSettingsVersion>=3 ||
            s.MasterRecipeSettingsVersion>=4 && AdjustmentFields.RefinementScalars.Contains(field) ||
            s.MasterRecipeSettingsVersion>=5 && AdjustmentFields.V5RefinementScalars.Contains(field));
        var identity=field is F.Contrast or F.Saturation ? 1.0 : 0.0;var scale=Scale(s);
        if(scaled && scale==0 && value!=identity) throw new AdjustmentTransferException(AdjustmentFailure.Unrepresentable,field.ID());
        var model=field.Spec().WindowsModel;
        AdjustmentSnapshot? TryClamped(double raw)
        {
            if(!scaled || s.MasterRecipeID==null || scale==1 || !double.IsFinite(raw) ||
                model.Min is not {} min || model.Max is not {} max || raw>=min && raw<=max) return null;
            var clamped=AdjustmentTransferValues.SetLogical(s,field,Math.Clamp(raw,min,max));
            return EffectiveNumbers(clamped)[field]==value ? clamped : null;
        }
        if(precise is {} exact) {
            var rawExact=!scaled ? exact : scale==0 ? identity : identity+(exact-identity)/scale;
            if(TryClamped(rawExact) is {} clampedExact) return clampedExact;
            var preferred=AdjustmentTransferValues.SetLogical(s,field,rawExact);
            if(EffectiveNumbers(preferred)[field]==value)return preferred;
        }
        var logical=!scaled ? value : scale==0 ? identity : identity+(value-identity)/scale;
        if(TryClamped(logical) is {} clampedLogical) return clampedLogical;
        var candidate=AdjustmentTransferValues.SetLogical(s,field,logical);
        if(EffectiveNumbers(candidate)[field]==value) return candidate;
        var native=field.HslIndex()!=null || AdjustmentTransferValues.ToneFields.ContainsKey(field) ||
            AdjustmentTransferValues.AtmosphereFields.ContainsKey(field) || AdjustmentTransferValues.V5ExtraScalars.Contains(field)
            ? logical : candidate.Values[(int)AdjustmentTransferValues.Scalars[field]];
        foreach(var neighbor in new[]{Math.BitDecrement(native),Math.BitIncrement(native),(double)MathF.BitDecrement((float)native),(double)MathF.BitIncrement((float)native)}) {
            try {
                var alternative=field.HslIndex() is {} index ? candidate with {Hsl=(candidate.Hsl ?? new()).WithValue(index/8,index%8,neighbor)} : NativeValue(candidate,field,neighbor);
                if(EffectiveNumbers(alternative)[field]==value) return alternative;
            } catch(ArgumentException) { }
        }
        throw new AdjustmentTransferException(AdjustmentFailure.Unrepresentable,field.ID());
    }
    private static AdjustmentSnapshot NativeValue(AdjustmentSnapshot s,F field,double value)
    {
        s = s.Normalized();
        if(AdjustmentTransferValues.ToneFields.ContainsKey(field) ||
            AdjustmentTransferValues.AtmosphereFields.ContainsKey(field) ||
            AdjustmentTransferValues.V5ExtraScalars.Contains(field))
            return AdjustmentTransferValues.SetLogical(s,field,value);
        var values=(double[])s.Values.Clone(); values[(int)AdjustmentTransferValues.Scalars[field]]=value;
        var result=s with {Values=values};_=result.Restore();return result;
    }
}
