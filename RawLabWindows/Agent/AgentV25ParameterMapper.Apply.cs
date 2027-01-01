using System.Globalization;
using System.IO;
using System.Text.Json;

namespace RawLab.Windows.Agent;

public static partial class AgentV25ParameterMapper
{
    private static bool IsWhitelistedField(string key, out double? uiMin, out double? uiMax, out bool hdrSupported)
    {
        uiMin = null;
        uiMax = null;
        hdrSupported = false;

        if (AdjustmentFieldSpec.V25ParametersById.TryGetValue(key, out var desc))
        {
            uiMin = desc.WindowsUI.Min ?? desc.WindowsModel.Min;
            uiMax = desc.WindowsUI.Max ?? desc.WindowsModel.Max;
            hdrSupported = desc.WindowsUI.Modes.Contains("hdr", StringComparer.OrdinalIgnoreCase);
            if (key == "light.exposure" && uiMin is null)
            {
                uiMin = desc.WindowsModel.Min ?? -5.0;
                uiMax = desc.WindowsModel.Max ?? 5.0;
            }
            return true;
        }

        if (key.StartsWith("color.hsl.", StringComparison.Ordinal))
        {
            var parts = key.Split('.');
            if (parts.Length == 4 &&
                parts[2] is "hue" or "saturation" or "lightness" &&
                HslChannelNames.Contains(parts[3], StringComparer.Ordinal))
            {
                uiMin = -100.0;
                uiMax = 100.0;
                hdrSupported = true;
                return true;
            }
        }

        if (key is "detail.sharpening.luminance_v2" or "detail.sharpening.radius" or "detail.sharpening.detail" or "detail.sharpening.masking")
        {
            hdrSupported = false;
            (uiMin, uiMax) = key switch
            {
                "detail.sharpening.radius" => (AdjustmentFieldSpec.Fields.DetailSharpeningRadius.WindowsModel.Min, AdjustmentFieldSpec.Fields.DetailSharpeningRadius.WindowsModel.Max),
                "detail.sharpening.detail" => (AdjustmentFieldSpec.Fields.DetailSharpeningDetail.WindowsModel.Min, AdjustmentFieldSpec.Fields.DetailSharpeningDetail.WindowsModel.Max),
                "detail.sharpening.masking" => (AdjustmentFieldSpec.Fields.DetailSharpeningMasking.WindowsModel.Min, AdjustmentFieldSpec.Fields.DetailSharpeningMasking.WindowsModel.Max),
                _ => (null, null)
            };
            return true;
        }

        if (IsWaveletDenoiseField(key))
        {
            hdrSupported = false;
            (uiMin, uiMax) = key == "detail.denoise.enabled" ? ((double?)null, (double?)null) : (0.0, 100.0);
            return true;
        }

        if (key is "hdr.peak_limit_ev" or "hdr.sdr_exposure_ev" or "hdr.sdr_contrast" or "hdr.sdr_saturation")
        {
            hdrSupported = true;
            (uiMin, uiMax) = key switch
            {
                "hdr.peak_limit_ev" => (0.0, 6.0),
                "hdr.sdr_exposure_ev" => (-4.0, 4.0),
                _ => (-100.0, 100.0)
            };
            return true;
        }

        return IsAdvancedFieldWhitelisted(key, out uiMin, out uiMax, out hdrSupported);
    }

    private static bool IsWaveletDenoiseField(string key) =>
        key is "detail.denoise.enabled" or "detail.denoise.luma" or "detail.denoise.chroma" or "detail.denoise.coarse";

    private static bool CanAdjustWaveletDenoise(Adjustments settings, bool isRaster, bool? waveletAvailable, bool aiDenoisePreparing) =>
        !settings.IsHDREditing &&
        !(!isRaster && settings.AIDenoiseEnabled) &&
        !aiDenoisePreparing &&
        (waveletAvailable ?? Native.WaveletDenoiseAvailable());

    private static void ReportScrubbedDenoiseFields(IReadOnlyList<string> scrubbedFields, ICollection<string>? leftOut)
    {
        if (leftOut == null) return;
        foreach (var rawKey in scrubbedFields)
        {
            var key = ResolveCanonicalKey(rawKey);
            if (IsWaveletDenoiseField(key) && !leftOut.Contains(key))
                leftOut.Add(key);
        }
    }

    private static bool IsBooleanField(string key) =>
        key is "detail.sharpening.luminance_v2" or "detail.denoise.enabled" or "looks.optical_diffusion.enabled" or "looks.film_emulsion.enabled" ||
        IsAdvancedBooleanField(key);

    private static bool IsEnumOrReferenceField(string key) =>
        key is "light.exposure_mode" or "color.white_balance.mode" or "looks.reference" ||
        IsAdvancedEnumOrObjectField(key);

    private static bool ApplyScalarField(string key, double value, bool isDiff, bool isProtocol, Adjustments settings, bool isRaster = false)
    {
        switch (key)
        {
            case "light.exposure":
                SetStandardParameter(Parameter.Exposure, value, isDiff, isProtocol: true, settings,
                    minUi: settings.IsHDREditing ? -4 : -5,
                    maxUi: settings.IsHDREditing ? 4 : 5);
                return true;
            case "light.contrast":
                SetStandardParameter(Parameter.Contrast, value, isDiff, isProtocol, settings);
                return true;
            case "light.highlights":
                SetStandardParameter(Parameter.Highlights, value, isDiff, isProtocol, settings);
                return true;
            case "light.shadows":
                SetStandardParameter(Parameter.Shadows, value, isDiff, isProtocol, settings);
                return true;
            case "light.s_curve":
                SetStandardParameter(Parameter.ToneCurve, value, isDiff, isProtocol, settings);
                return true;
            case "color.white_balance.temperature_kelvin":
            case "color.white_balance.tint":
                ApplyWhiteBalanceScalar(key.EndsWith("tint", StringComparison.Ordinal) ? Parameter.Tint : Parameter.Temperature, value, isDiff, settings, isRaster);
                return true;
            case "color.saturation":
                SetStandardParameter(Parameter.Saturation, value, isDiff, isProtocol, settings);
                return true;
            case "detail.sharpening":
                SetStandardParameter(Parameter.Sharpening, value, isDiff, isProtocol, settings);
                return true;
            case "looks.strength":
                SetStandardParameter(Parameter.Strength, value, isDiff, isProtocol, settings);
                return true;
            case "tone.black_point":
                SetToneControl(ToneControlParameter.BlackPoint, value, isDiff, settings);
                return true;
            case "tone.white_point":
                SetToneControl(ToneControlParameter.WhitePoint, value, isDiff, settings);
                return true;
            case "color.vibrance":
                SetToneControl(ToneControlParameter.Vibrance, value, isDiff, settings);
                return true;
            case "effects.clarity":
                SetAtmosphereControl(AtmosphereParameter.Clarity, value, isDiff, settings);
                return true;
            case "effects.dehaze":
                SetAtmosphereControl(AtmosphereParameter.Dehaze, value, isDiff, settings);
                return true;
            case "effects.texture":
                SetAtmosphereControl(AtmosphereParameter.Texture, value, isDiff, settings);
                return true;
            case "effects.vignette.amount":
                SetEffectControl(PhotoEffectParameter.VignetteAmount, value, isDiff, settings);
                return true;
            case "effects.vignette.midpoint":
                SetEffectControl(PhotoEffectParameter.VignetteMidpoint, value, isDiff, settings);
                return true;
            case "effects.vignette.roundness":
                SetEffectControl(PhotoEffectParameter.VignetteRoundness, value, isDiff, settings);
                return true;
            case "effects.vignette.feather":
                SetEffectControl(PhotoEffectParameter.VignetteFeather, value, isDiff, settings);
                return true;
            case "effects.vignette.highlights":
                SetEffectControl(PhotoEffectParameter.VignetteHighlights, value, isDiff, settings);
                return true;
            case "effects.grain.amount":
                SetEffectControl(PhotoEffectParameter.GrainAmount, value, isDiff, settings);
                return true;
            case "effects.grain.size":
                SetEffectControl(PhotoEffectParameter.GrainSize, value, isDiff, settings);
                return true;
            case "effects.grain.roughness":
                SetEffectControl(PhotoEffectParameter.GrainRoughness, value, isDiff, settings);
                return true;
            case "effects.halation.amount":
            {
                var cur = isDiff ? settings.FilmOptics.HalationAmount : 0.0;
                settings.FilmOptics = settings.FilmOptics with { HalationAmount = Math.Clamp(cur + value, 0, 100) };
                return true;
            }
            case "effects.halation.threshold":
            {
                var cur = isDiff ? settings.FilmOptics.HalationThreshold : 0.0;
                settings.FilmOptics = settings.FilmOptics with { HalationThreshold = Math.Clamp(cur + value, 0, 100) };
                return true;
            }
            case "effects.halation.radius":
            {
                var cur = isDiff ? settings.FilmOptics.HalationRadius : 0.0;
                settings.FilmOptics = settings.FilmOptics with { HalationRadius = Math.Clamp(cur + value, 0, 100) };
                return true;
            }
            case "effects.halation.hue":
            {
                var cur = isDiff ? settings.FilmOptics.HalationHue : 0.0;
                settings.FilmOptics = settings.FilmOptics with { HalationHue = Math.Clamp(cur + value, -100, 100) };
                return true;
            }
            case "effects.bloom.amount":
            {
                var cur = isDiff ? settings.FilmOptics.BloomAmount : 0.0;
                settings.FilmOptics = settings.FilmOptics with { BloomAmount = Math.Clamp(cur + value, 0, 100) };
                return true;
            }
            case "effects.bloom.threshold":
            {
                var cur = isDiff ? settings.FilmOptics.BloomThreshold : 0.0;
                settings.FilmOptics = settings.FilmOptics with { BloomThreshold = Math.Clamp(cur + value, 0, 100) };
                return true;
            }
            case "effects.bloom.radius":
            {
                var cur = isDiff ? settings.FilmOptics.BloomRadius : 0.0;
                settings.FilmOptics = settings.FilmOptics with { BloomRadius = Math.Clamp(cur + value, 0, 100) };
                return true;
            }
            case "detail.sharpening.radius":
                settings.ApplySharpenV2Edit(radius: isDiff ? settings.SharpenV2.Radius + value : value);
                return true;
            case "detail.sharpening.detail":
                settings.ApplySharpenV2Edit(detail: isDiff ? settings.SharpenV2.Detail + value : value);
                return true;
            case "detail.sharpening.masking":
                settings.ApplySharpenV2Edit(masking: isDiff ? settings.SharpenV2.Masking + value : value);
                return true;
            case "detail.denoise.luma":
                settings.Denoise = settings.Denoise with { Enabled = true, Luma = Math.Clamp((isDiff ? settings.Denoise.Luma : 0) + value, 0, 100) };
                return true;
            case "detail.denoise.chroma":
                settings.Denoise = settings.Denoise with { Enabled = true, Chroma = Math.Clamp((isDiff ? settings.Denoise.Chroma : 0) + value, 0, 100) };
                return true;
            case "detail.denoise.coarse":
                settings.Denoise = settings.Denoise with { Enabled = true, Coarse = Math.Clamp((isDiff ? settings.Denoise.Coarse : 0) + value, 0, 100) };
                return true;
            case "hdr.peak_limit_ev":
                settings.SetHDRRendition(HDRRenditionParameter.PeakLimitEV, (isDiff ? settings.EditingHDRRenditionValue(HDRRenditionParameter.PeakLimitEV) : 0) + value);
                return true;
            case "hdr.sdr_exposure_ev":
                settings.SetHDRRendition(HDRRenditionParameter.SdrExposureEV, (isDiff ? settings.EditingHDRRenditionValue(HDRRenditionParameter.SdrExposureEV) : 0) + value);
                return true;
            case "hdr.sdr_contrast":
                settings.SetHDRRendition(HDRRenditionParameter.SdrContrast, (isDiff ? settings.EditingHDRRenditionValue(HDRRenditionParameter.SdrContrast) : 0) + value);
                return true;
            case "hdr.sdr_saturation":
                settings.SetHDRRendition(HDRRenditionParameter.SdrSaturation, (isDiff ? settings.EditingHDRRenditionValue(HDRRenditionParameter.SdrSaturation) : 0) + value);
                return true;
        }

        if (key.StartsWith("color.hsl.", StringComparison.Ordinal))
        {
            var parts = key.Split('.');
            if (parts.Length == 4)
            {
                var axis = parts[2] switch { "hue" => 0, "saturation" => 1, "lightness" => 2, _ => -1 };
                var ch = Array.IndexOf(HslChannelNames, parts[3]);
                if (axis >= 0 && ch >= 0)
                {
                    var cur = isDiff ? settings.EditingHsl.Value(axis, ch) : 0.0;
                    settings.EditingHsl = settings.EditingHsl.WithValue(axis, ch, Math.Clamp(cur + value, -100, 100));
                    return true;
                }
            }
        }

        return TryApplyAdvancedScalarField(key, value, isDiff, settings);
    }

    private static void ApplyWhiteBalanceScalar(Parameter id, double value, bool isDiff, Adjustments settings, bool isRaster)
    {
        if (isRaster && !settings.IsHDREditing)
            settings.SetRasterWhiteBalance(id, isDiff ? settings[id] + value : value);
        else
            SetStandardParameter(id, value, isDiff, isProtocol: true, settings);
    }

    private static void SetStandardParameter(
        Parameter id,
        double value,
        bool isDiff,
        bool isProtocol,
        Adjustments settings,
        double? minUi = null,
        double? maxUi = null)
    {
        var spec = ParameterSpec.All[(int)id];
        if (isProtocol)
        {
            var nextModel = isDiff ? settings[id] + value : value;
            var lo = minUi ?? spec.Min;
            var hi = maxUi ?? spec.Max;
            settings.Set(id, Math.Clamp(nextModel, lo, hi));
            return;
        }
        var currentDisplay = spec.ToDisplay(settings[id]);
        var nextDisplay = isDiff ? currentDisplay + value : value;
        var clampedDisplay = Math.Clamp(nextDisplay, minUi ?? spec.DisplayMin, maxUi ?? spec.DisplayMax);
        settings.Set(id, Math.Clamp(spec.ToCanonical(clampedDisplay), spec.Min, spec.Max));
    }

    private static void SetToneControl(ToneControlParameter id, double value, bool isDiff, Adjustments settings)
    {
        var cur = isDiff ? settings.EditingToneValue(id) : 0.0;
        settings.SetTone(id, Math.Clamp(cur + value, -100, 100));
    }

    private static void SetAtmosphereControl(AtmosphereParameter id, double value, bool isDiff, Adjustments settings)
    {
        var cur = isDiff ? settings.EditingAtmosphereValue(id) : 0.0;
        settings.SetAtmosphere(id, Math.Clamp(cur + value, -100, 100));
    }

    private static void SetEffectControl(PhotoEffectParameter id, double value, bool isDiff, Adjustments settings)
    {
        var spec = PhotoEffectSpec.For(id);
        var cur = isDiff ? settings.EditingEffects[id] : 0.0;
        settings.SetEffect(id, Math.Clamp(cur + value, spec.Min, spec.Max));
    }

    private static void ClearMasterRecipeForLookChange(Adjustments settings, bool recipeReferenceOnly, bool isRaster)
    {
        if (!recipeReferenceOnly && settings.IsOverlayRecipeActive)
            settings.ClearMasterRecipe(isRaw: !isRaster);
        else
            settings.ClearMasterRecipeReferenceOnly();
    }

    /// <returns>找不到这个外观时为 false：照片保持原样，由调用方告诉代理这一项没有应用。</returns>
    private static bool ApplyLookReference(
        object? rawRef,
        Adjustments settings,
        ref string? filmId,
        IReadOnlyList<FilmEntry>? films,
        string? heldFilmId,
        bool recipeReferenceOnly,
        bool isRaster = false)
    {
        if (rawRef == null || rawRef is JsonElement { ValueKind: JsonValueKind.Null })
        {
            filmId = null;
            ClearMasterRecipeForLookChange(settings, recipeReferenceOnly, isRaster);
            return true;
        }

        string? id = rawRef as string;
        string? kind = null;
        if (id == null)
        {
            var el = rawRef is JsonElement je ? je : JsonSerializer.SerializeToElement(rawRef);
            if (el.ValueKind == JsonValueKind.Object)
            {
                if (el.TryGetProperty("id", out var idEl))
                    id = idEl.ValueKind switch { JsonValueKind.String => idEl.GetString(), JsonValueKind.Null => "", _ => null };
                if (el.TryGetProperty("kind", out var kindEl) && kindEl.ValueKind == JsonValueKind.String)
                    kind = kindEl.GetString();
            }
        }

        var isNeutral = string.Equals(kind, "neutral", StringComparison.OrdinalIgnoreCase);
        if (id == null && !isNeutral) return false; // 没有能用的 id（例如只写了 name）：看不出要哪个外观，不能当成清除
        if (isNeutral || string.IsNullOrWhiteSpace(id))
        {
            filmId = null;
            ClearMasterRecipeForLookChange(settings, recipeReferenceOnly, isRaster);
            return true;
        }

        if ((string.Equals(kind, "master_recipe", StringComparison.OrdinalIgnoreCase) ||
             string.Equals(kind, "recipe", StringComparison.OrdinalIgnoreCase) ||
             kind == null) &&
            MasterRecipe.Find(id) is { } recipe)
        {
            if (recipe.Retired)
            {
                if (string.Equals(settings.MasterRecipeID, recipe.Id, StringComparison.Ordinal))
                {
                    filmId = null;
                    return true;
                }
                return false;
            }
            if (recipeReferenceOnly) settings.SetMasterRecipeReferenceOnly(recipe);
            else if (settings.MasterRecipeID != recipe.Id || !settings.IsOverlayRecipeActive)
                settings.ApplyMasterRecipe(recipe, isRaw: !isRaster);
            filmId = null;
            return true;
        }

        if (films != null)
        {
            var matched = films.FirstOrDefault(f =>
                string.Equals(f.Name, id, StringComparison.OrdinalIgnoreCase) ||
                string.Equals(f.Path, id, StringComparison.OrdinalIgnoreCase) ||
                string.Equals(Path.GetFileName(f.Path), id, StringComparison.OrdinalIgnoreCase) || // list_catalog_looks 给的是文件名
                (!string.IsNullOrEmpty(f.Path) && string.Equals(Path.GetFileNameWithoutExtension(f.Path), id, StringComparison.OrdinalIgnoreCase)));
            if (matched != null)
            {
                ClearMasterRecipeForLookChange(settings, recipeReferenceOnly, isRaster);
                filmId = matched.Path;
                return true;
            }
            if (File.Exists(id))
            {
                ClearMasterRecipeForLookChange(settings, recipeReferenceOnly, isRaster);
                filmId = Path.GetFullPath(id);
                return true;
            }
            // 照片已经在用、只是文件暂时不在的外观照旧保留。
            if (!string.Equals(id, heldFilmId, StringComparison.OrdinalIgnoreCase)) return false;
        }

        ClearMasterRecipeForLookChange(settings, recipeReferenceOnly, isRaster);
        filmId = id;
        return true;
    }

    private static void CopyCoreState(Adjustments source, Adjustments target)
    {
        foreach (Parameter p in Enum.GetValues<Parameter>())
            target.Set(p, source[p]);
        target.ExposureMode = source.ExposureMode;
        target.Hsl = new HslSettings(source.Hsl.Values);
        target.ToneControls = source.ToneControls;
        target.Atmosphere = source.Atmosphere;
        target.ColorGrading = source.ColorGrading;
        target.Curve = source.Curve;
        target.Calibration = source.Calibration;
        target.PointColor = source.PointColor;
        target.SelectiveColor = source.SelectiveColor;
        target.BwMixer = source.BwMixer;
        target.SharpenV2 = source.SharpenV2;
        target.FilmOptics = source.FilmOptics;
        target.Effects = source.Effects;
        target.Denoise = source.Denoise;
        target.Geometry = source.Geometry;
        target.Lens = source.Lens;
        target.LocalMasks = source.LocalMasks.Copy();
        target.OpticalDiffusionJson = source.OpticalDiffusionJson;
        target.FilmEmulsionJson = source.FilmEmulsionJson;
        target.ClearMasterRecipeReferenceOnly();
    }

    private static bool TryGetSanitizedNumber(IReadOnlyDictionary<string, object?> map, string key, out double val)
    {
        val = 0;
        return map.TryGetValue(key, out var raw) && TryGetFiniteDouble(raw, out val);
    }

    public static bool TryGetFiniteDouble(object? value, out double number)
    {
        number = 0;
        switch (value)
        {
            case double d when double.IsFinite(d):
                number = d;
                return true;
            case float f when float.IsFinite(f):
                number = f;
                return true;
            case int i:
                number = i;
                return true;
            case long l:
                number = l;
                return true;
            case decimal dec:
                number = (double)dec;
                return double.IsFinite(number);
            case JsonElement je when je.ValueKind == JsonValueKind.Number && je.TryGetDouble(out var jd) && double.IsFinite(jd):
                number = jd;
                return true;
            case string s when double.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out var parsed) && double.IsFinite(parsed):
                number = parsed;
                return true;
            default:
                return false;
        }
    }

    private static bool TryGetBool(object? value, out bool flag)
    {
        flag = false;
        switch (value)
        {
            case bool b:
                flag = b;
                return true;
            case JsonElement je when je.ValueKind is JsonValueKind.True or JsonValueKind.False:
                flag = je.GetBoolean();
                return true;
            default:
                return false;
        }
    }
}
