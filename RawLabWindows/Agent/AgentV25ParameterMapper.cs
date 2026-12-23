using System.Globalization;
using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;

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

    public static AgentClampSanitizeReport SanitizeAndClampChangesWithReport(
        IReadOnlyDictionary<string, object?> rawChanges,
        string mode,
        IReadOnlyDictionary<string, object?> currentUiState,
        bool isHdrEditing,
        bool allowLocalMasks = true, bool disambiguateDiffTargets = true)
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

            if (key is "effects.grain.tone_curve" or "effects.grain.format_preset")
            {
                if (TrySanitizeAdvancedObjectField(key, rawVal, out var enumSanitized, out _))
                    sanitized[key] = enumSanitized;
                else
                    scrubbed.Add(rawKey);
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
        bool preserveLocalMasksOnReplace = true, bool disambiguateDiffTargets = true)
    {
        rawChanges = FillRasterData(rawChanges, settings.LocalMasks);
        var currentUi = SnapshotUIState(settings, filmId);
        var report = SanitizeAndClampChangesWithReport(
            rawChanges,
            mode,
            currentUi,
            settings.IsHDREditing,
            allowLocalMasks: true, disambiguateDiffTargets: disambiguateDiffTargets);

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
            if (IsGeometryField(key))
                continue;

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

            if (TryApplyAdvancedNonScalarField(key, value, settings))
            {
                applied.Add(key);
                continue;
            }

            if (!TryGetFiniteDouble(value, out var num))
                continue;

            if (ApplyScalarField(key, num, isDiff, isProtocol, settings))
                applied.Add(key);
        }

        ApplyGeometryBatch(report.SanitizedChanges, isDiff, isProtocol, settings, applied);
        return applied;
    }

    /// <summary>
    /// 代理看到的蒙版没有栅格数据，送回时从照片当前的蒙版 stored 补齐：图层 id、组件 id 和给出的其他栅格字段都要一致。
    /// 找不到唯一对应的蒙版就抛出异常，调用方不得应用这次修改。
    /// </summary>
    internal static IReadOnlyDictionary<string, object?> FillRasterData(
        IReadOnlyDictionary<string, object?> changes, LocalMaskStackSettings stored)
    {
        var filled = changes.ToDictionary(kv => kv.Key, kv => kv.Value, StringComparer.Ordinal);
        foreach (var (key, value) in changes)
        {
            if (value == null || ResolveCanonicalKey(key) != "local.masks") continue;
            try
            {
                var root = JsonSerializer.SerializeToNode(value);
                var layers = root as JsonArray ?? (root as JsonObject)?["layers"] as JsonArray ?? (root as JsonObject)?["masks"] as JsonArray;
                if (layers == null) continue;
                foreach (var layer in layers.OfType<JsonObject>()) FillRasterData(layer, stored);
                filled[key] = JsonSerializer.SerializeToElement(root);
            }
            // 同一对象里有重复字段时 JsonObject 读不出来。
            catch (ArgumentException error) { throw new AgentRpcException(AgentIpcErrorCode.InvalidParams, error.Message, inner: error); }
        }
        return filled;
    }

    private static void FillRasterData(JsonObject layer, LocalMaskStackSettings stored)
    {
        var layerId = Text(layer["id"]) ?? "";
        var rasters = stored.Layers.Where(l => l.Id == layerId).SelectMany(l => l.Components).Where(c => c.Raster != null).ToList();
        AgentRpcException NotFound(string id) => new(AgentIpcErrorCode.InvalidParams,
            $"Image mask not found: layer \"{layerId}\", component \"{id}\". Send it back as listed, with the same ids, size and source");

        if (layer["components"] is not JsonArray components)
        {
            // 没有组件列表的图层会被当成一个新形状，不能让它顶替已有的图像蒙版。
            if (IsRaster(layer))
            {
                if (layer["raster"] is not JsonObject flat || !flat.ContainsKey("data")) throw NotFound(layerId);
            }
            else if (rasters.Count > 0 && !NamesShape(layer)) throw NotFound(rasters[0].Id);
            return;
        }
        foreach (var component in components.OfType<JsonObject>())
        {
            var id = Text(component["id"]) ?? "";
            var given = component["raster"];
            if (!IsRaster(component))
            {
                if (!NamesShape(component) && rasters.Any(c => c.Id == id)) throw NotFound(id);
                continue;
            }
            if (given != null && (given is not JsonObject fields || fields.ContainsKey("data"))) continue;
            var matches = rasters.Where(c => c.Id == id && MatchesRaster(given as JsonObject, c.Raster!)).Select(c => c.Raster!).Distinct().ToList();
            if (matches.Count != 1) throw NotFound(id);
            component["kind"] = "raster";
            component["raster"] = new JsonObject
            {
                ["width"] = matches[0].Width, ["height"] = matches[0].Height,
                ["encoding"] = LocalMaskRasterParams.Encoding, ["data"] = matches[0].Data
            };
            if (matches[0].Source != null) component["raster"]!["source"] = matches[0].Source;
        }
    }

    private static bool MatchesRaster(JsonObject? given, LocalMaskRasterParams raster) =>
        given == null || given.All(field => field.Key switch
        {
            "width" => Number(field.Value) == raster.Width,
            "height" => Number(field.Value) == raster.Height,
            "encoding" => Text(field.Value) == LocalMaskRasterParams.Encoding,
            "source" => raster.Source != null && Text(field.Value) == raster.Source,
            _ => false
        });

    private static bool IsRaster(JsonObject node) =>
        Text(node["kind"]) == "raster" || (node["kind"] == null && node["raster"] != null);

    /// <summary>是否明确写了一种参数形状；认不出的 kind 不算，否则会被简写格式当成径向渐变。</summary>
    private static bool NamesShape(JsonObject node) => node["kind"] is { } kind
        ? Text(kind) is "linear" or "linear_gradient" or "radial" or "radial_gradient" or "brush" or "luminance_range" or "color_range" or "low_sat_protect"
        : new[] { "linear", "radial", "brush", "luminance_range", "color_range", "low_sat_protect" }.Any(key => node[key] != null);

    private static string? Text(JsonNode? node) => node is JsonValue value && value.TryGetValue<string>(out var text) ? text : null;

    private static double? Number(JsonNode? node) => node is JsonValue value && value.TryGetValue<double>(out var number) ? number : null;

    public static bool TryParseLocalMaskStack(object? raw, out LocalMaskStackSettings stack) =>
        TryParseFlexibleLocalMaskStack(raw, out stack) && RasterDataDecodes(stack);

    // 栅格数据只有 lutools 能解码；坏数据写进照片后无法渲染，所以整项不改。
    private static bool RasterDataDecodes(LocalMaskStackSettings stack)
    {
        if (!stack.Layers.Any(l => l.Components.Any(c => c.Raster != null))) return true;
        try
        {
            _ = new AdjustmentPayload(new AdjustmentSource("masks", false, 1), new Dictionary<AdjustmentField, JsonElement>(), localMasks: stack);
            return true;
        }
        catch (AdjustmentTransferException) { return false; }
    }

    private static object? SerializeLocalMasksForState(LocalMaskStackSettings stack)
    {
        if (stack.Layers.Count == 0)
            return null;
        return JsonSerializer.SerializeToElement(stack);
    }
}
