using System.Globalization;
using System.IO;
using System.Text.Json;

namespace RawLab.Windows.Agent;

public sealed record AgentClampSanitizeReport(
    Dictionary<string, object?> SanitizedChanges,
    IReadOnlyList<string> ClampedFields,
    IReadOnlyList<string> ScrubbedFields,
    LocalMaskStackSettings? ParsedLocalMasks = null,
    bool HasLocalMaskOverride = false);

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
        return FriendlyAliases.TryGetValue(trimmed, out var canonical) ? canonical : trimmed;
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
            ["light.exposure_mode"] = s.ExposureMode switch { 0 => "scene", 2 => "sensor", _ => "preview" },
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

        // Preserve convenient flat aliases matching darkroom-agent-v1 prompts & replay snapshots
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
            ["local.masks.count"] = s.LocalMasks.Layers.Count
        };
    }

    public static AgentClampSanitizeReport SanitizeAndClampChangesWithReport(
        IReadOnlyDictionary<string, object?> rawChanges,
        string mode,
        IReadOnlyDictionary<string, object?> currentUiState,
        bool isHdrEditing,
        bool allowLocalMasks = true)
    {
        var sanitized = new Dictionary<string, object?>(StringComparer.Ordinal);
        var clamped = new List<string>();
        var scrubbed = new List<string>();
        LocalMaskStackSettings? parsedMasks = null;
        var hasMaskOverride = false;

        foreach (var (rawKey, rawVal) in rawChanges)
        {
            var key = ResolveCanonicalKey(rawKey);
            if (string.IsNullOrEmpty(key))
            {
                scrubbed.Add(rawKey);
                continue;
            }

            if (key == "local.masks")
            {
                if (!allowLocalMasks || isHdrEditing)
                {
                    scrubbed.Add(rawKey);
                    continue;
                }
                if (TryParseLocalMaskStack(rawVal, out var stack))
                {
                    parsedMasks = stack;
                    hasMaskOverride = true;
                    sanitized[key] = rawVal;
                }
                else
                {
                    scrubbed.Add(rawKey);
                }
                continue;
            }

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

            if (rawVal is string strVal && IsEnumOrReferenceField(key))
            {
                sanitized[key] = strVal;
                continue;
            }

            if (key == "looks.reference" && (rawVal == null || rawVal is JsonElement { ValueKind: JsonValueKind.Null or JsonValueKind.Object } || rawVal is IDictionary<string, object?>))
            {
                sanitized[key] = rawVal;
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
                targetVal = currVal + numericVal;
            }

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

        return new AgentClampSanitizeReport(sanitized, clamped, scrubbed, parsedMasks, hasMaskOverride);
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

        if (string.Equals(mode, "replace", StringComparison.OrdinalIgnoreCase) &&
            currentSettings.LocalMasks.Layers.Count > 0 &&
            !sanitizedChanges.ContainsKey("local.masks"))
        {
            // Explicit check when replace could drop masks unless preserved/confirmed
            reasons.Add("mask_stack_replace");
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
        bool preserveLocalMasksOnReplace = true)
    {
        var currentUi = SnapshotUIState(settings, filmId);
        var report = SanitizeAndClampChangesWithReport(
            rawChanges,
            mode,
            currentUi,
            settings.IsHDREditing,
            allowLocalMasks: true);

        if (string.Equals(mode, "replace", StringComparison.OrdinalIgnoreCase))
        {
            var preservedMasks = preserveLocalMasksOnReplace ? settings.LocalMasks.Copy() : new LocalMaskStackSettings();
            var asShot = settings.AsShot;
            var isHdr = settings.IsHDREditing;
            var existingHdr = settings.HDR;
            var defaults = new Adjustments();
            if (asShot != null) defaults.ResolveWhiteBalance(asShot);
            if (isHdr && existingHdr != null) defaults.HDR = new HDRSettings { Mode = HDRMode.Hdr };
            if (preserveLocalMasksOnReplace && !preservedMasks.IsDefault) defaults.LocalMasks = preservedMasks;
            CopyCoreState(defaults, settings);
            filmId = null;
        }

        var isDiff = string.Equals(mode, "diff", StringComparison.OrdinalIgnoreCase);
        var isProtocol = string.Equals(units, "protocol", StringComparison.OrdinalIgnoreCase);
        var applied = new List<string>();

        foreach (var (key, value) in report.SanitizedChanges)
        {
            if (key == "local.masks" && report.ParsedLocalMasks != null)
            {
                settings.LocalMasks = report.ParsedLocalMasks.Copy();
                applied.Add(key);
                continue;
            }

            if (key == "looks.reference")
            {
                ApplyLookReference(value, settings, ref filmId, films);
                applied.Add(key);
                continue;
            }

            if (key == "light.exposure_mode" && value is string modeStr)
            {
                settings.ExposureMode = modeStr switch { "scene" => 0, "sensor" => 2, _ => 1 };
                applied.Add(key);
                continue;
            }

            if (key == "color.white_balance.mode" && value is string wbMode &&
                string.Equals(wbMode, "as_shot", StringComparison.OrdinalIgnoreCase))
            {
                settings.ResetWhiteBalance();
                applied.Add(key);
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

            if (!TryGetFiniteDouble(value, out var num))
                continue;

            if (ApplyScalarField(key, num, isDiff, isProtocol, settings))
                applied.Add(key);
        }

        return applied;
    }

    public static bool TryParseLocalMaskStack(object? raw, out LocalMaskStackSettings stack)
    {
        stack = new LocalMaskStackSettings();
        if (raw == null) return true;
        try
        {
            var json = raw is JsonElement el ? el : JsonSerializer.SerializeToElement(raw);
            if (json.ValueKind == JsonValueKind.Null) return true;
            if (json.ValueKind == JsonValueKind.Object && json.TryGetProperty("layers", out _))
            {
                var parsed = JsonSerializer.Deserialize<LocalMaskStackSettings>(json.GetRawText());
                if (parsed != null && parsed.IsValid)
                {
                    stack = parsed;
                    return true;
                }
            }
            // Simplified mask array format: [{ id?, name, kind: "linear"|"radial", ... }]
            var layerArray = json.ValueKind == JsonValueKind.Array
                ? json
                : json.ValueKind == JsonValueKind.Object && json.TryGetProperty("masks", out var masksEl) && masksEl.ValueKind == JsonValueKind.Array
                    ? masksEl
                    : default;
            if (layerArray.ValueKind == JsonValueKind.Array)
            {
                var layers = new List<LocalMaskLayer>();
                var idx = 0;
                foreach (var item in layerArray.EnumerateArray())
                {
                    if (item.ValueKind != JsonValueKind.Object) continue;
                    idx++;
                    var layerId = item.TryGetProperty("id", out var idEl) && idEl.ValueKind == JsonValueKind.String
                        ? idEl.GetString()!
                        : $"mask-{idx}";
                    var name = item.TryGetProperty("name", out var nameEl) && nameEl.ValueKind == JsonValueKind.String
                        ? nameEl.GetString()!
                        : $"Mask {idx}";
                    var kindStr = item.TryGetProperty("kind", out var kindEl) && kindEl.ValueKind == JsonValueKind.String
                        ? kindEl.GetString() ?? "radial"
                        : "radial";
                    var enabled = !item.TryGetProperty("enabled", out var enEl) || enEl.ValueKind != JsonValueKind.False;
                    var inverted = item.TryGetProperty("inverted", out var invEl) && invEl.ValueKind == JsonValueKind.True;
                    var amount = item.TryGetProperty("amount", out var amtEl) && amtEl.TryGetDouble(out var a) ? Math.Clamp(a, 0, 100) : 100.0;

                    LocalMaskComponent comp;
                    if (kindStr is "linear" or "linear_gradient")
                    {
                        var sx = item.TryGetProperty("start_x", out var sxE) && sxE.TryGetDouble(out var sxV) ? sxV : 0.25;
                        var sy = item.TryGetProperty("start_y", out var syE) && syE.TryGetDouble(out var syV) ? syV : 0.5;
                        var ex = item.TryGetProperty("end_x", out var exE) && exE.TryGetDouble(out var exV) ? exV : 0.75;
                        var ey = item.TryGetProperty("end_y", out var eyE) && eyE.TryGetDouble(out var eyV) ? eyV : 0.5;
                        var feather = item.TryGetProperty("feather", out var fE) && fE.TryGetDouble(out var fV) ? Math.Clamp(fV, 0, 100) : 50.0;
                        comp = new LocalMaskComponent(
                            LocalMaskComponentKind.LinearGradient,
                            op: LocalMaskOp.Add,
                            linear: new LocalMaskLinearParams(new(sx, sy), new(ex, ey), feather));
                    }
                    else
                    {
                        var cx = item.TryGetProperty("center_x", out var cxE) && cxE.TryGetDouble(out var cxV) ? cxV : 0.5;
                        var cy = item.TryGetProperty("center_y", out var cyE) && cyE.TryGetDouble(out var cyV) ? cyV : 0.5;
                        var rx = item.TryGetProperty("radius_x", out var rxE) && rxE.TryGetDouble(out var rxV) ? Math.Clamp(rxV, 0.01, 2.0) : 0.25;
                        var ry = item.TryGetProperty("radius_y", out var ryE) && ryE.TryGetDouble(out var ryV) ? Math.Clamp(ryV, 0.01, 2.0) : 0.25;
                        var feather = item.TryGetProperty("feather", out var fE) && fE.TryGetDouble(out var fV) ? Math.Clamp(fV, 0, 100) : 50.0;
                        comp = new LocalMaskComponent(
                            LocalMaskComponentKind.RadialGradient,
                            op: LocalMaskOp.Add,
                            radial: new LocalMaskRadialParams(new(cx, cy), rx, ry, 0, feather, 50));
                    }

                    var adjEl = item.TryGetProperty("adjustments", out var adjNode) && adjNode.ValueKind == JsonValueKind.Object ? adjNode : item;
                    double ReadAdj(string k, double min, double max) =>
                        adjEl.TryGetProperty(k, out var elVal) && elVal.TryGetDouble(out var dv) && double.IsFinite(dv)
                            ? Math.Clamp(dv, min, max)
                            : 0.0;
                    var expAdj = ReadAdj("exposure_ev", -4, 4);
                    if (expAdj == 0) expAdj = ReadAdj("exposure", -4, 4);
                    if (expAdj == 0) expAdj = ReadAdj("light.exposure", -4, 4);
                    var adjs = new LocalMaskAdjustments(
                        ExposureEv: expAdj,
                        Contrast: ReadAdj("contrast", -100, 100) / 100.0,
                        Highlights: -ReadAdj("highlights", -100, 100) / 100.0,
                        Shadows: ReadAdj("shadows", -100, 100) / 100.0,
                        BlackPoint: ReadAdj("black_point", -100, 100) / 100.0,
                        WhitePoint: ReadAdj("white_point", -100, 100) / 100.0,
                        Temperature: ReadAdj("temperature", -100, 100),
                        Tint: ReadAdj("tint", -100, 100),
                        Saturation: ReadAdj("saturation", -100, 100) / 100.0,
                        Texture: ReadAdj("texture", -100, 100) / 100.0,
                        Clarity: ReadAdj("clarity", -100, 100) / 100.0,
                        Dehaze: ReadAdj("dehaze", -100, 100) / 100.0,
                        Sharpening: ReadAdj("sharpening", -100, 100) / 100.0,
                        Denoise: ReadAdj("denoise", 0, 100) / 100.0);
                    layers.Add(new LocalMaskLayer(layerId, name, enabled, inverted, amount, [comp], adjs));
                }
                stack = new LocalMaskStackSettings(layers);
                return stack.IsValid;
            }
        }
        catch
        {
            return false;
        }
        return false;
    }

    private static object? SerializeLocalMasksForState(LocalMaskStackSettings stack)
    {
        if (stack.Layers.Count == 0)
            return null;
        return JsonSerializer.SerializeToElement(stack);
    }
}
