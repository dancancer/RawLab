using System.Globalization;
using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace RawLab.Windows.Agent;

internal sealed record AgentMaskEditResolution(
    Dictionary<string, object?> Changes,
    LocalMaskStackSettings? Stack,
    bool HadMaskPart,
    Native.AgentMaskEditReason Reason,
    string Detail,
    int Added,
    int Changed,
    int Removed)
{
    public bool IsRefused => HadMaskPart && Reason != Native.AgentMaskEditReason.Ok;
    public bool HasChanges => Added > 0 || Changed > 0 || Removed > 0;
    public string? UiRefusal => IsRefused ? AgentV25ParameterMapper.LocalizedMaskRefusal(Reason) : null;
    public Dictionary<string, object?>? ReplyObject => HadMaskPart
        ? new Dictionary<string, object?>(StringComparer.Ordinal)
        {
            ["status"] = IsRefused ? "refused" : "applied",
            ["reason"] = Native.WireReason(Reason),
            ["detail"] = Detail,
            ["added"] = Added,
            ["changed"] = Changed,
            ["removed"] = Removed
        }
        : null;
}

public sealed record AgentClampSanitizeReport(
    Dictionary<string, object?> SanitizedChanges,
    IReadOnlyList<string> ClampedFields,
    IReadOnlyList<string> ScrubbedFields);

public static partial class AgentV25ParameterMapper
{
    public const double MaxLargeJumpExposureEv = 2.0;
    public const double MaxLargeJumpShadowsUi = 55.0;

    private static readonly Dictionary<string, string> FriendlyAliases = new(StringComparer.OrdinalIgnoreCase)
    {
        ["exposure"] = "light.exposure",
        ["exposure_ev"] = "light.exposure",
        ["contrast"] = "light.contrast",
        ["highlights"] = "light.highlights",
        ["shadows"] = "light.shadows",
        ["s_curve"] = "light.s_curve",
        ["tone_curve"] = "light.s_curve",
        ["black_point"] = "tone.black_point",
        ["white_point"] = "tone.white_point",
        ["temperature"] = "color.white_balance.temperature_kelvin",
        ["tint"] = "color.white_balance.tint",
        ["saturation"] = "color.saturation",
        ["vibrance"] = "color.vibrance",
        ["clarity"] = "effects.clarity",
        ["dehaze"] = "effects.dehaze",
        ["texture"] = "effects.texture",
        ["sharpening"] = "detail.sharpening",
        ["sharpening_radius"] = "detail.sharpening.radius",
        ["sharpening_detail"] = "detail.sharpening.detail",
        ["sharpening_masking"] = "detail.sharpening.masking",
        ["vignette"] = "effects.vignette.amount",
        ["vignette_amount"] = "effects.vignette.amount",
        ["grain"] = "effects.grain.amount",
        ["grain_amount"] = "effects.grain.amount",
        ["halation"] = "effects.halation.amount",
        ["halation_amount"] = "effects.halation.amount",
        ["bloom"] = "effects.bloom.amount",
        ["bloom_amount"] = "effects.bloom.amount",
        ["look_strength"] = "looks.strength",
        ["strength"] = "looks.strength",
        ["mask_stack"] = "local.masks",
        ["local_masks"] = "local.masks"
    };

    private static readonly string[] HslChannelNames =
        ["red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"];

    public static string ResolveCanonicalKey(string rawKey)
    {
        var trimmed = rawKey?.Trim() ?? "";
        return FriendlyAliases.TryGetValue(trimmed, out var canonical) ? canonical : ResolveAdvancedAlias(trimmed);
    }

    public static Dictionary<string, object?> SnapshotState(
        Adjustments settings,
        string? filmId,
        string? activePhotoPath,
        string windowId,
        bool isRaw,
        int processingVersion = 3,
        EditProvenance? provenance = null,
        string? activeSessionId = null,
        string? baselineSnapshotId = null,
        bool takeoverLocked = false)
    {
        var uiState = SnapshotUIState(settings, filmId, isRaw);
        uiState["local.masks"] = LocalMaskRasterParams.WithoutData(uiState["local.masks"]);
        var modelState = SnapshotModelParameters(settings, filmId);
        var rendition = settings.IsHDREditing ? "hdr" : "sdr";
        Dictionary<string, object?>? provObj = provenance == null
            ? null
            : new Dictionary<string, object?>
            {
                ["source_kind"] = provenance.SourceKind.ToProtocolString(),
                ["source_note"] = provenance.SourceNote,
                ["source_timestamp_ms"] = provenance.SourceTimestampMs
            };
        return new Dictionary<string, object?>
        {
            ["version"] = 1,
            ["ipc_protocol_version"] = 1,
            ["schema_version"] = 25,
            ["processing_version"] = processingVersion,
            ["state_protocol"] = "v25",
            ["units"] = "ui",
            ["window_id"] = windowId,
            ["photo_path"] = activePhotoPath,
            ["rendition"] = rendition,
            ["mode"] = rendition,
            ["is_raw"] = isRaw,
            ["takeover_locked"] = takeoverLocked,
            ["active_session_id"] = activeSessionId,
            ["baseline_snapshot_id"] = baselineSnapshotId,
            ["provenance"] = provObj,
            ["state_ui"] = uiState,
            ["parameters"] = modelState
        };
    }

    public static Dictionary<string, object?> SnapshotUIState(Adjustments settings, string? filmId, bool isRaw = true)
    {
        var s = settings;
        var ui = new Dictionary<string, object?>(StringComparer.Ordinal)
        {
            ["light.exposure"] = Math.Round(s[Parameter.Exposure], 4),
            ["light.exposure_mode"] = s.ExposureMode switch { 0 => "scene", 1 => "preview", 2 => "sensor", _ => "preview_display" },
            ["light.contrast"] = Math.Round(ParameterSpec.All[(int)Parameter.Contrast].ToDisplay(s[Parameter.Contrast]), 3),
            ["light.highlights"] = Math.Round(ParameterSpec.All[(int)Parameter.Highlights].ToDisplay(s[Parameter.Highlights]), 3),
            ["light.shadows"] = Math.Round(ParameterSpec.All[(int)Parameter.Shadows].ToDisplay(s[Parameter.Shadows]), 3),
            ["light.s_curve"] = Math.Round(ParameterSpec.All[(int)Parameter.ToneCurve].ToDisplay(s[Parameter.ToneCurve]), 3),
            ["tone.black_point"] = Math.Round(s.EditingToneValue(ToneControlParameter.BlackPoint), 3),
            ["tone.white_point"] = Math.Round(s.EditingToneValue(ToneControlParameter.WhitePoint), 3),
            ["color.white_balance.mode"] = s.CameraWhiteBalance ? "as_shot" : "temperature",
            ["color.white_balance.temperature_kelvin"] = Math.Round(s[Parameter.Temperature], 2),
            ["color.white_balance.tint"] = Math.Round(s[Parameter.Tint], 2),
            ["color.saturation"] = Math.Round(ParameterSpec.All[(int)Parameter.Saturation].ToDisplay(s[Parameter.Saturation]), 3),
            ["color.vibrance"] = Math.Round(s.EditingToneValue(ToneControlParameter.Vibrance), 3),
            ["effects.clarity"] = Math.Round(s.EditingAtmosphereValue(AtmosphereParameter.Clarity), 3),
            ["effects.dehaze"] = Math.Round(s.EditingAtmosphereValue(AtmosphereParameter.Dehaze), 3),
            ["effects.texture"] = Math.Round(s.IsHDREditing ? s.Atmosphere[AtmosphereParameter.Texture] : s.EditingAtmosphereValue(AtmosphereParameter.Texture), 3),
            ["effects.vignette.amount"] = Math.Round(s.EditingEffects.VignetteAmount, 3),
            ["effects.vignette.midpoint"] = Math.Round(s.EditingEffects.VignetteMidpoint, 3),
            ["effects.vignette.roundness"] = Math.Round(s.EditingEffects.VignetteRoundness, 3),
            ["effects.vignette.feather"] = Math.Round(s.EditingEffects.VignetteFeather, 3),
            ["effects.vignette.highlights"] = Math.Round(s.EditingEffects.VignetteHighlights, 3),
            ["effects.grain.amount"] = Math.Round(s.EditingEffects.GrainAmount, 3),
            ["effects.grain.size"] = Math.Round(s.EditingEffects.GrainSize, 3),
            ["effects.grain.roughness"] = Math.Round(s.EditingEffects.GrainRoughness, 3),
            ["effects.halation.amount"] = Math.Round(s.FilmOptics.HalationAmount, 3),
            ["effects.halation.threshold"] = Math.Round(s.FilmOptics.HalationThreshold, 3),
            ["effects.halation.radius"] = Math.Round(s.FilmOptics.HalationRadius, 3),
            ["effects.halation.hue"] = Math.Round(s.FilmOptics.HalationHue, 3),
            ["effects.bloom.amount"] = Math.Round(s.FilmOptics.BloomAmount, 3),
            ["effects.bloom.threshold"] = Math.Round(s.FilmOptics.BloomThreshold, 3),
            ["effects.bloom.radius"] = Math.Round(s.FilmOptics.BloomRadius, 3),
            ["detail.sharpening"] = Math.Round(ParameterSpec.All[(int)Parameter.Sharpening].ToDisplay(s[Parameter.Sharpening]), 3),
            ["detail.sharpening.luminance_v2"] = s.SharpenV2.LuminanceV2,
            ["detail.sharpening.radius"] = Math.Round(s.SharpenV2.Radius, 3),
            ["detail.sharpening.detail"] = Math.Round(s.SharpenV2.Detail, 3),
            ["detail.sharpening.masking"] = Math.Round(s.SharpenV2.Masking, 3),
            ["detail.denoise.enabled"] = s.Denoise.Enabled,
            ["detail.denoise.luma"] = Math.Round(s.Denoise.Luma, 3),
            ["detail.denoise.chroma"] = Math.Round(s.Denoise.Chroma, 3),
            ["detail.denoise.coarse"] = Math.Round(s.Denoise.Coarse, 3),
            ["looks.strength"] = Math.Round(ParameterSpec.All[(int)Parameter.Strength].ToDisplay(s[Parameter.Strength]), 3),
            ["looks.reference"] = s.MasterRecipeID != null
                ? new Dictionary<string, object?> { ["id"] = s.MasterRecipeID, ["kind"] = "master_recipe" }
                : !string.IsNullOrWhiteSpace(filmId)
                    ? new Dictionary<string, object?> { ["id"] = filmId, ["kind"] = "film_lut" }
                    : null,
            ["looks.recipe_overlay"] = s.IsOverlayRecipeActive && s.RecipeOverlay is { } ov
                ? new Dictionary<string, object?>
                {
                    ["id"] = ov.Id,
                    ["exposure"] = Math.Round(ov.Exposure, 4),
                    ["highlights"] = Math.Round(ov.Highlights, 4),
                    ["shadows"] = Math.Round(ov.Shadows, 4),
                    ["tint"] = Math.Round(ov.Tint, 2),
                    ["strength"] = Math.Round(s[Parameter.Strength], 4)
                }
                : null,
            ["local.masks"] = SerializeLocalMasksForState(s.LocalMasks)
        };

        var hsl = s.EditingHsl;
        for (var ch = 0; ch < 8; ch++)
        {
            ui[$"color.hsl.hue.{HslChannelNames[ch]}"] = Math.Round(hsl.Value(0, ch), 2);
            ui[$"color.hsl.saturation.{HslChannelNames[ch]}"] = Math.Round(hsl.Value(1, ch), 2);
            ui[$"color.hsl.lightness.{HslChannelNames[ch]}"] = Math.Round(hsl.Value(2, ch), 2);
        }

        if (s.IsHDREditing && s.HDR is { } hdr)
        {
            ui["hdr.peak_limit_ev"] = Math.Round(hdr.RenditionSettings.PeakLimitEV, 3);
            ui["hdr.sdr_exposure_ev"] = Math.Round(hdr.RenditionSettings.SdrExposureEV, 3);
            ui["hdr.sdr_contrast"] = Math.Round(hdr.RenditionSettings.SdrContrast, 3);
            ui["hdr.sdr_saturation"] = Math.Round(hdr.RenditionSettings.SdrSaturation, 3);
        }

        MergeAdvancedSnapshot(s, ui);
        ui["exposure"] = ui["light.exposure"];
        ui["contrast"] = ui["light.contrast"];
        ui["highlights"] = ui["light.highlights"];
        ui["shadows"] = ui["light.shadows"];
        ui["black_point"] = ui["tone.black_point"];
        ui["white_point"] = ui["tone.white_point"];
        ui["temperature"] = isRaw ? ui["color.white_balance.temperature_kelvin"] : Math.Round(s[Parameter.Temperature] - 6500.0, 2);
        ui["tint"] = ui["color.white_balance.tint"];
        ui["saturation"] = ui["color.saturation"];
        ui["vibrance"] = ui["color.vibrance"];
        ui["clarity"] = ui["effects.clarity"];
        ui["dehaze"] = ui["effects.dehaze"];
        ui["texture"] = ui["effects.texture"];
        ui["sharpening"] = ui["detail.sharpening"];
        return ui;
    }

    private static Dictionary<string, object?> SnapshotModelParameters(Adjustments s, string? filmId)
    {
        return new Dictionary<string, object?>(StringComparer.Ordinal)
        {
            ["light.exposure"] = Math.Round(s[Parameter.Exposure], 4),
            ["light.contrast"] = Math.Round(s[Parameter.Contrast], 4),
            ["light.highlights"] = Math.Round(s[Parameter.Highlights], 4),
            ["light.shadows"] = Math.Round(s[Parameter.Shadows], 4),
            ["light.s_curve"] = Math.Round(s[Parameter.ToneCurve], 4),
            ["tone.black_point"] = Math.Round(s.EditingToneValue(ToneControlParameter.BlackPoint), 4),
            ["tone.white_point"] = Math.Round(s.EditingToneValue(ToneControlParameter.WhitePoint), 4),
            ["color.white_balance.temperature_kelvin"] = Math.Round(s[Parameter.Temperature], 2),
            ["color.white_balance.tint"] = Math.Round(s[Parameter.Tint], 2),
            ["color.saturation"] = Math.Round(s[Parameter.Saturation], 4),
            ["color.vibrance"] = Math.Round(s.EditingToneValue(ToneControlParameter.Vibrance), 4),
            ["effects.clarity"] = Math.Round(s.EditingAtmosphereValue(AtmosphereParameter.Clarity), 4),
            ["effects.dehaze"] = Math.Round(s.EditingAtmosphereValue(AtmosphereParameter.Dehaze), 4),
            ["effects.texture"] = Math.Round(s.Atmosphere[AtmosphereParameter.Texture], 4),
            ["detail.sharpening"] = Math.Round(s[Parameter.Sharpening], 4),
            ["looks.strength"] = Math.Round(s[Parameter.Strength], 4),
            ["looks.film_id"] = filmId,
            ["looks.master_recipe_id"] = s.MasterRecipeID,
            ["looks.recipe_overlay"] = s.IsOverlayRecipeActive ? s.RecipeOverlay!.ToCanonicalJsonObject() : null,
            ["local.masks.count"] = s.LocalMasks.Layers.Count
        };
    }

    public static double ResolveDiffNumericTarget(string fieldId, double current, double input)
    {
        if (string.Equals(fieldId, "color.white_balance.temperature_kelvin", StringComparison.Ordinal))
        {
            if (current >= 2000.0 && input >= 2000.0 && input <= 50000.0)
                return input;
        }
        else if (fieldId is "effects.halation.threshold" or "effects.bloom.threshold" or "detail.sharpening.masking")
        {
            if (current >= 50.0 && input >= 40.0 && input <= 98.0 && (current + input) > 99.0)
                return input;
        }
        else if (fieldId is "geometry.crop.width" or "geometry.crop.height")
        {
            if (current >= 50.0 && input >= 10.0 && input <= 99.5 && (current + input) > 100.5)
                return input;
        }
        return current + input;
    }

    /// <summary>只处理蒙版以外的字段；蒙版由 <see cref="ResolveMaskEdit"/> 合并。</summary>
    public static AgentClampSanitizeReport SanitizeAndClampChangesWithReport(
        IReadOnlyDictionary<string, object?> rawChanges,
        string mode,
        IReadOnlyDictionary<string, object?> currentUiState,
        bool isHdrEditing,
        bool disambiguateDiffTargets = true)
    {
        var sanitized = new Dictionary<string, object?>(StringComparer.Ordinal);
        var clamped = new List<string>();
        var scrubbed = new List<string>();

        foreach (var (rawKey, rawVal) in rawChanges)
        {
            var key = ResolveCanonicalKey(rawKey);
            if (string.IsNullOrEmpty(key))
            {
                scrubbed.Add(rawKey);
                continue;
            }

            if (key == "local.masks")
                continue;

            if (!IsWhitelistedField(key, out var uiMin, out var uiMax, out var hdrSupported))
            {
                scrubbed.Add(rawKey);
                continue;
            }

            if (isHdrEditing && !hdrSupported)
            {
                scrubbed.Add(rawKey);
                continue;
            }

            if (TryGetBool(rawVal, out var boolVal) && IsBooleanField(key))
            {
                sanitized[key] = boolVal;
                continue;
            }

            if (key is "effects.grain.tone_curve" or "effects.grain.format_preset")
            {
                if (TrySanitizeAdvancedObjectField(key, rawVal, out var enumSanitized, out _))
                    sanitized[key] = enumSanitized;
                else
                    scrubbed.Add(rawKey);
                continue;
            }

            if (IsEnumOrReferenceField(key) &&
                (rawVal is string strVal ? strVal : rawVal is JsonElement { ValueKind: JsonValueKind.String } strEl ? strEl.GetString() : null) is { } enumStr)
            {
                sanitized[key] = enumStr;
                continue;
            }

            if (key == "looks.reference" && (rawVal == null || rawVal is JsonElement { ValueKind: JsonValueKind.Null or JsonValueKind.Object } || rawVal is IDictionary<string, object?>))
            {
                sanitized[key] = rawVal;
                continue;
            }

            if (TrySanitizeAdvancedObjectField(key, rawVal, out var advSanitized, out var advClamped))
            {
                sanitized[key] = advSanitized;
                if (advClamped) clamped.Add(key);
                continue;
            }

            if (!TryGetFiniteDouble(rawVal, out var numericVal))
            {
                scrubbed.Add(rawKey);
                continue;
            }

            var targetVal = numericVal;
            if (string.Equals(mode, "diff", StringComparison.OrdinalIgnoreCase) &&
                currentUiState.TryGetValue(key, out var currObj) &&
                TryGetFiniteDouble(currObj, out var currVal))
            {
                targetVal = disambiguateDiffTargets ? ResolveDiffNumericTarget(key, currVal, numericVal) : (currVal + numericVal);
            }
            // 转满一圈就回到原位，再转一次不算超出范围。
            if (key == "geometry.quarter_turns")
                targetVal = (Math.Round(targetVal, MidpointRounding.AwayFromZero) % 4 + 4) % 4;

            if (uiMin.HasValue && uiMax.HasValue)
            {
                var clampedTarget = Math.Clamp(targetVal, uiMin.Value, uiMax.Value);
                if (Math.Abs(clampedTarget - targetVal) > 1e-9)
                {
                    clamped.Add(key);
                }
                sanitized[key] = string.Equals(mode, "diff", StringComparison.OrdinalIgnoreCase) &&
                                 currentUiState.TryGetValue(key, out var baseObj) &&
                                 TryGetFiniteDouble(baseObj, out var baseVal)
                    ? clampedTarget - baseVal
                    : clampedTarget;
            }
            else
            {
                sanitized[key] = numericVal;
            }
        }

        return new AgentClampSanitizeReport(sanitized, clamped, scrubbed);
    }

    public static AgentJumpCheckResult CheckLargeJump(
        IReadOnlyDictionary<string, object?> sanitizedChanges,
        string mode,
        Adjustments currentSettings)
    {
        var reasons = new List<string>();
        var currentExposure = currentSettings[Parameter.Exposure];
        var currentShadowsUi = ParameterSpec.All[(int)Parameter.Shadows].ToDisplay(currentSettings[Parameter.Shadows]);

        double deltaEv = 0;
        if (TryGetSanitizedNumber(sanitizedChanges, "light.exposure", out var evInput))
        {
            deltaEv = string.Equals(mode, "diff", StringComparison.OrdinalIgnoreCase)
                ? evInput
                : evInput - currentExposure;
            if (Math.Abs(deltaEv) > 2.0)
                reasons.Add("exposure_jump_gt_2.0_ev");
        }

        double deltaShadows = 0;
        if (TryGetSanitizedNumber(sanitizedChanges, "light.shadows", out var shInput))
        {
            deltaShadows = string.Equals(mode, "diff", StringComparison.OrdinalIgnoreCase)
                ? shInput
                : shInput - currentShadowsUi;
            if (Math.Abs(deltaShadows) > 55.0)
                reasons.Add("shadows_jump_gt_55");
        }

        return new AgentJumpCheckResult(reasons.Count > 0, reasons, deltaEv, deltaShadows);
    }

    internal static IReadOnlyList<string> ApplyChanges(
        IReadOnlyDictionary<string, object?> rawChanges,
        Adjustments settings,
        ref string? filmId,
        IReadOnlyList<FilmEntry>? films = null,
        string mode = "diff",
        string units = "ui",
        bool disambiguateDiffTargets = true,
        LocalMaskStackSettings? preResolvedMasks = null,
        ICollection<string>? leftOut = null,
        bool isNetDiff = false,
        bool isRaster = false,
        bool? waveletAvailable = null,
        bool aiDenoisePreparing = false)
    {
        LocalMaskStackSettings? resolvedMasks = preResolvedMasks;
        IReadOnlyDictionary<string, object?> nonMaskChanges = rawChanges;
        if (resolvedMasks == null)
        {
            var maskRes = ResolveMaskEdit(rawChanges, settings.LocalMasks, settings.IsHDREditing);
            nonMaskChanges = maskRes.Changes;
            if (!maskRes.IsRefused && maskRes.HasChanges && maskRes.Stack != null)
                resolvedMasks = maskRes.Stack;
        }

        var currentUi = SnapshotUIState(settings, filmId);
        var report = SanitizeAndClampChangesWithReport(
            nonMaskChanges,
            mode,
            currentUi,
            settings.IsHDREditing,
            disambiguateDiffTargets);
        // HDR 里不能换外观，类型不对的值也认不出来，上面已经拿掉：同样要告诉代理。原样传回照片现在的外观不算。
        if (leftOut != null && report.ScrubbedFields.Contains("looks.reference") &&
            JsonSerializer.Serialize(nonMaskChanges["looks.reference"]) != JsonSerializer.Serialize(currentUi["looks.reference"]))
            leftOut.Add("looks.reference");
        ReportScrubbedDenoiseFields(report.ScrubbedFields, leftOut);

        var heldFilmId = filmId;
        if (string.Equals(mode, "replace", StringComparison.OrdinalIgnoreCase))
        {
            // replace 只重置全局调色，不丢用户已做的蒙版、污点修复、几何、镜头校正与降噪。
            var preservedMasks = settings.LocalMasks.Copy();
            var asShot = settings.AsShot;
            var isHdr = settings.IsHDREditing;
            var existingHdr = settings.HDR;
            var defaults = new Adjustments
            {
                Geometry = settings.Geometry,
                Lens = settings.Lens,
                Denoise = settings.Denoise
            };
            if (isRaster) defaults.ExposureMode = settings.ExposureMode;
            else if (asShot != null) defaults.ResolveWhiteBalance(asShot);
            if (isHdr && existingHdr != null) defaults.HDR = new HDRSettings { Mode = HDRMode.Hdr };
            if (!preservedMasks.IsDefault) defaults.LocalMasks = preservedMasks;
            CopyCoreState(defaults, settings);
            filmId = null;
        }

        var isDiff = string.Equals(mode, "diff", StringComparison.OrdinalIgnoreCase);
        var isProtocol = string.Equals(units, "protocol", StringComparison.OrdinalIgnoreCase);
        var applied = new List<string>();

        if (resolvedMasks != null)
        {
            settings.LocalMasks = resolvedMasks.Copy();
            applied.Add("local.masks");
        }

        // 配方先换，白平衡模式排在色温/色调之前，降噪开关排在数值之后，确保同一次修改里的顺序不影响结果。
        var hasWbModeInBatch = report.SanitizedChanges.ContainsKey("color.white_balance.mode");
        var canDenoise = CanAdjustWaveletDenoise(settings, isRaster, waveletAvailable, aiDenoisePreparing);
        foreach (var (key, value) in report.SanitizedChanges.OrderBy(kv => kv.Key == "looks.reference" ? 0 : kv.Key == "color.white_balance.mode" ? 1 : kv.Key == "detail.denoise.enabled" ? 3 : 2))
        {
            if (IsGeometryField(key))
                continue;
            if (IsWaveletDenoiseField(key) && !canDenoise) { leftOut?.Add(key); continue; }

            if (key == "looks.reference")
            {
                if (ApplyLookReference(value, settings, ref filmId, films, heldFilmId, recipeReferenceOnly: isNetDiff, isRaster: isRaster)) applied.Add(key);
                else leftOut?.Add(key);
                continue;
            }

            if (key == "light.exposure_mode" && value is string modeStr)
            {
                int? parsed = modeStr.ToLowerInvariant() switch { "scene" => 0, "preview" => 1, "sensor" => 2, "preview_display" => 3, _ => null };
                if (parsed.HasValue) { settings.ExposureMode = parsed.Value; applied.Add(key); }
                else leftOut?.Add(key);
                continue;
            }

            if (isRaster && !settings.IsHDREditing && settings.IsLegacyMasterRecipeActive &&
                key is "color.white_balance.mode" or "color.white_balance.temperature_kelvin" or "color.white_balance.tint")
            {
                leftOut?.Add(key);
                continue;
            }

            if (key == "color.white_balance.mode" && value is string wbMode)
            {
                if (ApplyWhiteBalanceModeField(wbMode, settings, isRaster)) applied.Add(key);
                else leftOut?.Add(key);
                continue;
            }

            if (key == "detail.sharpening.luminance_v2" && TryGetBool(value, out var lumV2))
            {
                settings.ApplySharpenV2Edit(luminanceV2: lumV2);
                applied.Add(key);
                continue;
            }

            if (key == "detail.denoise.enabled" && TryGetBool(value, out var dnEnabled))
            {
                settings.Denoise = settings.Denoise with { Enabled = dnEnabled };
                applied.Add(key);
                continue;
            }

            if (TryApplyAdvancedNonScalarField(key, value, settings))
            {
                applied.Add(key);
                continue;
            }

            if (!TryGetFiniteDouble(value, out var num))
                continue;

            var useDiff = isDiff;
            if (isDiff && hasWbModeInBatch && key is "color.white_balance.temperature_kelvin" or "color.white_balance.tint" &&
                currentUi.TryGetValue(key, out var baseWbObj) && TryGetFiniteDouble(baseWbObj, out var baseWbVal))
            {
                num = baseWbVal + num;
                useDiff = false;
            }
            if (ApplyScalarField(key, num, useDiff, isProtocol, settings, isRaster))
                applied.Add(key);
        }

        ApplyGeometryBatch(report.SanitizedChanges, isDiff, isProtocol, settings, applied);
        return applied;
    }

    private static bool ApplyWhiteBalanceModeField(string wbMode, Adjustments settings, bool isRaster)
    {
        if (isRaster && !settings.IsHDREditing)
        {
            if (wbMode.Equals("camera", StringComparison.OrdinalIgnoreCase) || wbMode.Equals("none", StringComparison.OrdinalIgnoreCase) || wbMode.Equals("as_shot", StringComparison.OrdinalIgnoreCase))
            {
                settings.SetRelativeWhiteBalance(6500.0, 0.0);
                return true;
            }
            if (wbMode.Equals("temperature", StringComparison.OrdinalIgnoreCase) || wbMode.Equals("relative", StringComparison.OrdinalIgnoreCase))
            {
                settings.SetRelativeWhiteBalance(settings[Parameter.Temperature], settings[Parameter.Tint]);
                return true;
            }
            return false;
        }
        if (wbMode.Equals("as_shot", StringComparison.OrdinalIgnoreCase) || wbMode.Equals("camera", StringComparison.OrdinalIgnoreCase)) { settings.ResetWhiteBalance(); return true; }
        if (wbMode.Equals("temperature", StringComparison.OrdinalIgnoreCase)) { settings.SetCustomWhiteBalance(); return true; }
        return false;
    }

    /// <summary>
    /// 统一通过 lutools 单源核心按差异合并蒙版；客户端仅用严格解码器读取结果并映射本地化拒绝提示。
    /// </summary>
    /// <param name="known">助手最近看到或写入的蒙版；和 <paramref name="stored"/> 不同的图层不能改。不传表示不用核对；HDR 里反正不写蒙版，也不核对。</param>
    internal static AgentMaskEditResolution ResolveMaskEdit(
        IReadOnlyDictionary<string, object?> changes,
        LocalMaskStackSettings stored,
        bool isHdr,
        LocalMaskStackSettings? known = null)
    {
        var maskEntries = changes.Where(kv => ResolveCanonicalKey(kv.Key) == "local.masks").ToList();
        if (maskEntries.Count == 0)
        {
            var copy = new Dictionary<string, object?>(changes, StringComparer.Ordinal);
            return new AgentMaskEditResolution(copy, null, false, Native.AgentMaskEditReason.Ok, "", 0, 0, 0);
        }

        var resolved = changes
            .Where(kv => ResolveCanonicalKey(kv.Key) != "local.masks")
            .ToDictionary(kv => kv.Key, kv => kv.Value, StringComparer.Ordinal);

        var nonNull = maskEntries.Where(kv => !IsNullJsonValue(kv.Value)).ToList();
        if (nonNull.Count > 1)
        {
            return new AgentMaskEditResolution(
                resolved, null, true, Native.AgentMaskEditReason.MultipleLists,
                "More than one mask list in one edit", 0, 0, 0);
        }
        if (nonNull.Count == 0)
        {
            return new AgentMaskEditResolution(resolved, stored, true, Native.AgentMaskEditReason.Ok, "", 0, 0, 0);
        }

        string storedJson;
        string knownJson;
        string editJson;
        try
        {
            storedJson = JsonSerializer.Serialize(stored);
            knownJson = isHdr || known == null || ReferenceEquals(known, stored) ? storedJson : JsonSerializer.Serialize(known);
            editJson = SerializeJsonFragment(nonNull[0].Value);
        }
        catch
        {
            return new AgentMaskEditResolution(
                resolved, null, true, Native.AgentMaskEditReason.Malformed,
                "Mask edit value is not valid JSON", 0, 0, 0);
        }

        var coreRes = AgentMaskEditNative.ResultV1.Create();
        string canonicalJson, detail;
        int status;
        try { status = Native.sony2fuji_apply_agent_mask_edit(storedJson, knownJson, editJson, ref coreRes); }
        finally
        {
            canonicalJson = Native.ConsumeBlobUtf8(ref coreRes.CanonicalMasksJson);
            detail = Native.ConsumeBlobUtf8(ref coreRes.DetailUtf8);
        }
        if (status != 0)
            return new AgentMaskEditResolution(resolved, null, true, Native.AgentMaskEditReason.Malformed, "Core mask edit FFI failed", 0, 0, 0);
        if (coreRes.Reason != Native.AgentMaskEditReason.Ok)
            return new AgentMaskEditResolution(resolved, null, true, coreRes.Reason, detail, 0, 0, 0);

        int added = (int)coreRes.AddedLayers, changed = (int)coreRes.ChangedLayers, removed = (int)coreRes.RemovedLayers;
        if (isHdr)
        {
            return (added == 0 && changed == 0 && removed == 0)
                ? new AgentMaskEditResolution(resolved, stored, true, Native.AgentMaskEditReason.Ok, detail, 0, 0, 0)
                : new AgentMaskEditResolution(resolved, null, true, Native.AgentMaskEditReason.HdrUnsupported, "Masks cannot be edited in HDR mode", 0, 0, 0);
        }

        LocalMaskStackSettings? decoded = null;
        try { decoded = JsonSerializer.Deserialize<LocalMaskStackSettings>(canonicalJson); } catch { }
        if (decoded == null || !decoded.IsValid)
            return new AgentMaskEditResolution(resolved, null, true, Native.AgentMaskEditReason.Malformed, "Canonical mask output failed strict decode", 0, 0, 0);

        return new AgentMaskEditResolution(resolved, decoded, true, Native.AgentMaskEditReason.Ok, detail, added, changed, removed);
    }

    // 旧版本存下的图层和组件可能没有编号。编号由核心按固定规则补，列给代理、合并和比较用的是同一批。
    internal static LocalMaskStackSettings MasksWithIds(LocalMaskStackSettings masks) =>
        masks.Layers.All(l => l.Id.Length > 0 && l.Components.All(c => c.Id.Length > 0))
            ? masks
            : ResolveMaskEdit(new Dictionary<string, object?> { ["local.masks"] = Array.Empty<object>() }, masks, isHdr: false).Stack ?? masks;

    // 顶层 mask_stack 并入 changes；若 changes 里已有一份非 null 蒙版列表且本次亦非 null，则两份都保留由 ResolveMaskEdit 拒绝。
    public static void AddMaskStack(Dictionary<string, object?> changes, JsonElement list)
    {
        var maskEntries = changes.Where(kv => ResolveCanonicalKey(kv.Key) == "local.masks").ToList();
        if (list.ValueKind == JsonValueKind.Null) { if (maskEntries.Count == 0) changes["local.masks"] = list; return; }
        var targetKey = maskEntries.Any(kv => !IsNullJsonValue(kv.Value))
            ? new[] { "mask_stack", "local.masks", "local_masks", "masks" }
                .FirstOrDefault(a => !changes.TryGetValue(a, out var ex) || IsNullJsonValue(ex))
            : "local.masks";
        if (targetKey != null) changes[targetKey] = list;
    }

    internal static string LocalizedMaskRefusal(Native.AgentMaskEditReason reason) => reason switch
    {
        Native.AgentMaskEditReason.HdrUnsupported => Loc.Text("HDR 模式下无法编辑蒙版，已保留原有蒙版。"),
        Native.AgentMaskEditReason.RasterMismatch => Loc.Text("找不到对应的图像蒙版，已保留当前照片中的蒙版。"),
        Native.AgentMaskEditReason.ChangedSinceRead => Loc.Text("AI 助手没有看到最新的蒙版，已保留当前蒙版。"),
        _ => Loc.Text("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。")
    };

    /// <summary>提案卡片仅列出 > 0 的新增/修改/删除蒙版计数，按应用当前语言的 6 语单复数格式化。</summary>
    public static string SummarizeMaskChanges(LocalMaskStackSettings baseMasks, LocalMaskStackSettings targetMasks)
    {
        (baseMasks, targetMasks) = (MasksWithIds(baseMasks), MasksWithIds(targetMasks));
        var baseIds = baseMasks.Layers.Select(l => l.Id).ToHashSet(StringComparer.Ordinal);
        var targetIds = targetMasks.Layers.Select(l => l.Id).ToHashSet(StringComparer.Ordinal);
        var added = targetMasks.Layers.Count(l => !baseIds.Contains(l.Id));
        var changed = targetMasks.Layers.Count(l => baseIds.Contains(l.Id) && !baseMasks.Layers.Contains(l));
        var removed = baseMasks.Layers.Count(l => !targetIds.Contains(l.Id));
        var parts = new List<string>(3);
        if (added > 0)
            parts.Add(added == 1 ? Loc.Text("新增 1 个蒙版") : Loc.Format("新增 {0} 个蒙版", added));
        if (changed > 0)
            parts.Add(changed == 1 ? Loc.Text("修改 1 个蒙版") : Loc.Format("修改 {0} 个蒙版", changed));
        if (removed > 0)
            parts.Add(removed == 1 ? Loc.Text("删除 1 个蒙版") : Loc.Format("删除 {0} 个蒙版", removed));
        return string.Join(" · ", parts);
    }

    /// <summary>将 baseMasks -> targetMasks 的净蒙版变更编码为差分编辑列表（支持新增、修改、重置滑块/曲线/羽化及显式 remove）。</summary>
    internal static JsonElement? DiffMaskEditList(LocalMaskStackSettings baseMasks, LocalMaskStackSettings targetMasks)
    {
        (baseMasks, targetMasks) = (MasksWithIds(baseMasks), MasksWithIds(targetMasks));
        if (baseMasks.Equals(targetMasks)) return null;
        var targetIds = targetMasks.Layers.Select(l => l.Id).ToHashSet(StringComparer.Ordinal);
        var entries = new JsonArray();
        foreach (var old in baseMasks.Layers)
        {
            if (!targetIds.Contains(old.Id))
                entries.Add(new JsonObject { ["id"] = old.Id, ["remove"] = true });
        }
        foreach (var layer in targetMasks.Layers.Where(l => !baseMasks.Layers.Contains(l)))
        {
            var stackNode = JsonSerializer.SerializeToNode(new LocalMaskStackSettings([layer])) as JsonObject;
            var node = (stackNode?["layers"] as JsonArray)?[0]?.DeepClone() as JsonObject;
            if (node == null) continue;
            node["name"] = layer.Name; // 空名字编码时会省略，核心就会保留旧名或另起一个
            if (baseMasks.Layers.FirstOrDefault(l => l.Id == layer.Id) is { } old)
            {
                var newCompIds = layer.Components.Select(c => c.Id).ToHashSet(StringComparer.Ordinal);
                // 没变的组件不写：没点名就原样保留，图像数据也不用再带一遍。
                var comps = new JsonArray();
                foreach (var (comp, encoded) in layer.Components.Zip(node["components"]!.AsArray()))
                {
                    if (!old.Components.Contains(comp))
                        comps.Add(MaskComponentEdit(comp, encoded!.DeepClone().AsObject(), old.Components.FirstOrDefault(c => c.Id == comp.Id)));
                }
                foreach (var oldComp in old.Components)
                {
                    if (!newCompIds.Contains(oldComp.Id))
                        comps.Add(new JsonObject { ["id"] = oldComp.Id, ["remove"] = true });
                }
                node["components"] = comps;
            }
            entries.Add(node);
        }
        return entries.Count == 0 ? null : JsonSerializer.SerializeToElement(entries);
    }

    // 图像没变时只写羽化，不带数据；换了图像就写全，编码时省略的默认值会被核心当成沿用旧值。
    private static JsonObject MaskComponentEdit(LocalMaskComponent component, JsonObject encoded, LocalMaskComponent? old)
    {
        if (component.Raster is not { } raster || old?.Raster is not { } oldRaster) return encoded;
        var fields = encoded["raster"]!.AsObject();
        fields["feather"] = raster.Feather;
        if ((oldRaster with { Feather = raster.Feather }).Equals(raster))
        {
            fields.Remove("data");
        }
        else
        {
            fields["source"] = raster.Source ?? "";
            fields["rect"] = new JsonArray(raster.Rect.X0, raster.Rect.Y0, raster.Rect.X1, raster.Rect.Y1);
        }
        return encoded;
    }

    private static bool IsNullJsonValue(object? val) =>
        val == null || val is JsonElement { ValueKind: JsonValueKind.Null };

    private static string SerializeJsonFragment(object? raw) =>
        raw is JsonElement je ? je.GetRawText() : JsonSerializer.Serialize(raw);

    private static object? SerializeLocalMasksForState(LocalMaskStackSettings stack)
    {
        if (stack.Layers.Count == 0)
            return null;
        return JsonSerializer.SerializeToElement(MasksWithIds(stack));
    }
}
