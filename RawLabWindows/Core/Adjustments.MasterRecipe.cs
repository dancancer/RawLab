using System.Text.Json;
using System.Text.Json.Nodes;

namespace RawLab.Windows;

public sealed partial class Adjustments
{
    public RecipeOverlay? RecipeOverlay { get; private set; }
    public bool IsOverlayRecipeActive => !IsHDREditing && MasterRecipeID != null &&
        RecipeOverlay is { } ov && string.Equals(ov.Id, MasterRecipeID, StringComparison.Ordinal);
    public bool IsLegacyMasterRecipeActive => !IsHDREditing && MasterRecipeID != null && !IsOverlayRecipeActive;
    public double V6RefinementScale => MasterRecipeID != null && MasterRecipeSettingsVersion >= 6 ? Math.Clamp(this[Parameter.Strength], 0.0, 2.0) : 1;

    public JsonElement? RenderOpticalDiffusion() =>
        ScaleAnalogForRender(OpticalDiffusionJson, isFilmEmulsion: false, V6RefinementScale);

    public JsonElement? RenderFilmEmulsion() =>
        ScaleAnalogForRender(FilmEmulsionJson, isFilmEmulsion: true, V6RefinementScale);

    internal static JsonElement? ScaleAnalogObject(JsonElement element, bool isFilmEmulsion, double strength)
    {
        if (element.ValueKind != JsonValueKind.Object) return null;
        if (!element.TryGetProperty("enabled", out var enabledEl) || enabledEl.ValueKind != JsonValueKind.True)
            return element.Clone();
        var s = Math.Clamp(strength, 0.0, 2.0);
        if (Math.Abs(s - 1.0) <= 1e-12) return element.Clone();
        if (JsonNode.Parse(element.GetRawText()) is not JsonObject obj) return element.Clone();
        if (s == 0.0)
        {
            obj["enabled"] = false;
            if (!isFilmEmulsion && obj.ContainsKey("intensity")) obj["intensity"] = 0.0;
            if (isFilmEmulsion && obj.ContainsKey("strength")) obj["strength"] = 0.0;
        }
        else if (!isFilmEmulsion)
        {
            if (obj["intensity"] is JsonValue iv && iv.TryGetValue<double>(out var intensity) && double.IsFinite(intensity))
                obj["intensity"] = Math.Clamp(intensity * s, 0.0, 3.0);
        }
        else
        {
            if (obj["strength"] is JsonValue sv && sv.TryGetValue<double>(out var str) && double.IsFinite(str))
                obj["strength"] = Math.Clamp(str * s, 0.0, 1.0);
        }
        using var doc = JsonDocument.Parse(obj.ToJsonString());
        return doc.RootElement.Clone();
    }

    private static JsonElement? ScaleAnalogForRender(string? raw, bool isFilmEmulsion, double strength)
    {
        if (string.IsNullOrWhiteSpace(raw)) return null;
        using var doc = JsonDocument.Parse(raw);
        if (doc.RootElement.ValueKind != JsonValueKind.Object) return null;
        if (!doc.RootElement.TryGetProperty("enabled", out var enabledEl) || enabledEl.ValueKind != JsonValueKind.True)
            return null;
        var scaled = ScaleAnalogObject(doc.RootElement, isFilmEmulsion, strength);
        if (scaled is not { ValueKind: JsonValueKind.Object } obj) return null;
        if (!obj.TryGetProperty("enabled", out var scaledEnabled) || scaledEnabled.ValueKind != JsonValueKind.True)
            return null;
        return obj;
    }

    public void ApplyMasterRecipe(MasterRecipe recipe, bool isRaw = true)
    {
        recipe.Validate();
        if (recipe.Retired)
            throw new InvalidOperationException("Retired master recipe cannot be newly applied.");
        var wasLegacy = IsLegacyMasterRecipeActive;
        if (recipe.SettingsVersion >= 6)
        {
            if (wasLegacy)
            {
                values[(int)Parameter.Exposure] = 0;
                values[(int)Parameter.Highlights] = 0;
                values[(int)Parameter.Shadows] = 0;
                if (!isRaw || CameraWhiteBalance)
                {
                    CameraWhiteBalance = true;
                    values[(int)Parameter.Temperature] = isRaw ? (AsShot?.Temperature ?? 6500) : 6500;
                    values[(int)Parameter.Tint] = isRaw ? (AsShot?.Tint ?? 0) : 0;
                    if (!isRaw) AsShot = null;
                }
                else
                {
                    values[(int)Parameter.Tint] = 0;
                }
            }
            MasterRecipeID = recipe.Id;
            MasterRecipeSettingsVersion = recipe.SettingsVersion;
            RecipeOverlay = RecipeOverlay.FromRecipe(recipe);
            values[0] = 1;
            ApplyMasterRecipeStyleFields(recipe);
            return;
        }

        MasterRecipeID = recipe.Id;
        MasterRecipeSettingsVersion = recipe.SettingsVersion;
        RecipeOverlay = null;
        values[0] = 1;
        values[(int)Parameter.Exposure] = recipe.ExposureDelta;
        values[(int)Parameter.Shadows] = recipe.ShadowsDelta / 100.0;
        values[(int)Parameter.Highlights] = -recipe.HighlightsDelta / 100.0;
        values[(int)Parameter.Tint] = recipe.TintDelta;
        ApplyMasterRecipeStyleFields(recipe);
    }

    private void ApplyMasterRecipeStyleFields(MasterRecipe recipe)
    {
        values[(int)Parameter.Contrast] = 1.0 + recipe.ContrastDelta / 100.0;
        values[(int)Parameter.Saturation] = 1.0 + recipe.SaturationDelta / 100.0;
        Hsl = recipe.Hsl.Settings();
        if (recipe.SettingsVersion >= 4)
        {
            ToneControls = recipe.Tone!;
            Atmosphere = recipe.Atmosphere!;
            ColorGrading = recipe.Grading!;
            Curve = recipe.Curve!;
            values[(int)Parameter.ToneCurve] = 0;
        }
        if (recipe.SettingsVersion >= 5)
        {
            Calibration = recipe.Calibration ?? new();
            SelectiveColor = recipe.SelectiveColor ?? new();
            FilmOptics = recipe.FilmOptics ?? new();
            var g = recipe.Grain ?? new();
            Effects = Effects with
            {
                GrainAmount = g.Amount,
                GrainSize = g.Size,
                GrainRoughness = g.Roughness,
                GrainToneCurve = g.ToneCurve,
                GrainFormatPreset = g.FormatPreset
            };
        }
        if (recipe.SettingsVersion >= 6)
        {
            OpticalDiffusionJson = NormalizeOptionalJsonObject(recipe.OpticalDiffusion);
            FilmEmulsionJson = NormalizeOptionalJsonObject(recipe.FilmEmulsion);
        }
    }

    internal void SetMasterRecipeReferenceOnly(MasterRecipe recipe, RecipeOverlay? overlay = null)
    {
        MasterRecipeID = recipe.Id;
        MasterRecipeSettingsVersion = recipe.SettingsVersion;
        RecipeOverlay = overlay is { } ov && string.Equals(ov.Id, recipe.Id, StringComparison.Ordinal)
            ? ov.Normalized()
            : (recipe.SettingsVersion >= 6 ? RecipeOverlay.FromRecipe(recipe) : null);
    }

    internal void ClearMasterRecipeReferenceOnly()
    {
        MasterRecipeID = null;
        MasterRecipeSettingsVersion = 3;
        RecipeOverlay = null;
    }

    public bool HasNonOriginalBaseAdjustments(bool isRaw)
    {
        if (IsHDREditing) return false;
        if (Math.Abs(values[(int)Parameter.Exposure]) > 1e-9 ||
            Math.Abs(values[(int)Parameter.Highlights]) > 1e-9 ||
            Math.Abs(values[(int)Parameter.Shadows]) > 1e-9)
            return true;
        if (!isRaw)
            return Math.Abs(values[(int)Parameter.Temperature] - 6500.0) > 1e-9 ||
                   Math.Abs(values[(int)Parameter.Tint]) > 1e-9;
        if (!CameraWhiteBalance) return true;
        var baseTemp = AsShot?.Temperature ?? 6500.0;
        var baseTint = AsShot?.Tint ?? 0.0;
        return Math.Abs(values[(int)Parameter.Temperature] - baseTemp) > 1e-9 ||
               Math.Abs(values[(int)Parameter.Tint] - baseTint) > 1e-9;
    }

    public bool CanApplyMasterRecipeFromOriginal(bool isRaw) =>
        !IsHDREditing && MasterRecipeID != null && Recipe is { Retired: false } && HasNonOriginalBaseAdjustments(isRaw);

    public bool ApplyCurrentMasterRecipeFromOriginal(bool isRaw)
    {
        if (!CanApplyMasterRecipeFromOriginal(isRaw) || Recipe is not { } recipe) return false;
        var preserveStrength = IsOverlayRecipeActive ? this[Parameter.Strength] : 1.0;
        values[(int)Parameter.Exposure] = 0;
        values[(int)Parameter.Highlights] = 0;
        values[(int)Parameter.Shadows] = 0;
        CameraWhiteBalance = true;
        if (isRaw)
        {
            values[(int)Parameter.Temperature] = AsShot?.Temperature ?? 6500;
            values[(int)Parameter.Tint] = AsShot?.Tint ?? 0;
        }
        else
        {
            AsShot = null;
            values[(int)Parameter.Temperature] = 6500;
            values[(int)Parameter.Tint] = 0;
        }
        ApplyMasterRecipe(recipe, isRaw);
        if (IsOverlayRecipeActive)
            values[(int)Parameter.Strength] = Math.Clamp(preserveStrength, 0.0, 2.0);
        return true;
    }

    public void ClearMasterRecipe(bool isRaw = true)
    {
        if (MasterRecipeID == null) return;
        if (IsOverlayRecipeActive)
        {
            MasterRecipeID = null;
            MasterRecipeSettingsVersion = 3;
            RecipeOverlay = null;
            values[(int)Parameter.Strength] = 1;
            values[(int)Parameter.Contrast] = 1;
            values[(int)Parameter.Saturation] = 1;
            values[(int)Parameter.ToneCurve] = 0;
            Hsl = new();
            ToneControls = new();
            Atmosphere = new();
            ColorGrading = new();
            Curve = new();
            Calibration = new();
            SelectiveColor = new();
            FilmOptics = new();
            Effects = Effects with
            {
                GrainAmount = 0,
                GrainSize = 25,
                GrainRoughness = 50,
                GrainToneCurve = GrainToneCurve.Legacy,
                GrainFormatPreset = GrainFormatPreset.Custom
            };
            OpticalDiffusionJson = null;
            FilmEmulsionJson = null;
            return;
        }

        var scale = this[Parameter.Strength];
        var offset = this[Parameter.Tint] * scale;
        if (isRaw && (!CameraWhiteBalance || offset != 0) && AsShot == null)
            throw new System.IO.InvalidDataException(Loc.Text("缺少拍摄时白平衡数据，无法保留配方效果。"));
        var snapshot = Capture().Copy();
        foreach (var parameter in new[] { Parameter.Exposure, Parameter.Highlights, Parameter.Shadows })
            snapshot.Values[(int)parameter] *= scale;
        foreach (var parameter in new[] { Parameter.Contrast, Parameter.Saturation })
            snapshot.Values[(int)parameter] = 1.0 + (snapshot.Values[(int)parameter] - 1.0) * scale;
        var request = Request("", null, 0, null);
        snapshot.Values[(int)Parameter.Tint] = !isRaw ? 0 : request.WbMode == 3
            ? Math.Clamp((AsShot?.Tint ?? 0) + offset, -150, 150) : AsShot?.Tint ?? 0;
        if (!isRaw) snapshot.Values[(int)Parameter.Temperature] = 6500;
        snapshot.Values[(int)Parameter.ToneCurve] = Math.Clamp(this[Parameter.ToneCurve] * RefinementScale, -1, 1);
        var renderedCalibration = RenderCalibration;
        var renderedSelectiveColor = RenderSelectiveColor;
        var renderedFilmOptics = RenderFilmOptics;
        var renderedEffects = RenderEffects;
        snapshot = snapshot with
        {
            MasterRecipeID = null,
            MasterRecipeSettingsVersion = 3,
            RecipeOverlay = null,
            Hsl = RenderHsl,
            ToneControls = RenderToneControls,
            Atmosphere = RenderAtmosphere,
            ColorGrading = RenderGrading,
            Curve = RenderCurve,
            CameraCalibration = renderedCalibration.IsDefault ? null : renderedCalibration,
            SelectiveColor = renderedSelectiveColor.IsDefault ? null : renderedSelectiveColor,
            FilmOptics = renderedFilmOptics.IsDefault ? null : renderedFilmOptics,
            Effects = renderedEffects,
            CameraWhiteBalance = !isRaw || request.WbMode != 3,
            AsShotTemperature = isRaw ? snapshot.AsShotTemperature : null,
            AsShotTint = isRaw ? snapshot.AsShotTint : null
        };
        var independent = FromSnapshot(snapshot);
        values = independent.values;
        Hsl = independent.Hsl;
        ToneControls = independent.ToneControls;
        Atmosphere = independent.Atmosphere;
        ColorGrading = independent.ColorGrading;
        Curve = independent.Curve;
        Calibration = independent.Calibration;
        SelectiveColor = independent.SelectiveColor;
        FilmOptics = independent.FilmOptics;
        Effects = independent.Effects;
        CameraWhiteBalance = independent.CameraWhiteBalance;
        AsShot = independent.AsShot;
        MasterRecipeID = null;
        MasterRecipeSettingsVersion = 3;
        RecipeOverlay = null;
    }
}
