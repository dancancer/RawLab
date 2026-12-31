using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

public sealed record RecipeOverlay(
    string Id,
    double Exposure,
    double Highlights,
    double Shadows,
    double Tint)
{
    private static double NormZero(double v) => v == 0.0 ? 0.0 : v;

    public static RecipeOverlay FromRecipe(MasterRecipe recipe)
    {
        ArgumentNullException.ThrowIfNull(recipe);
        return new RecipeOverlay(
            recipe.Id,
            NormZero(recipe.ExposureDelta),
            NormZero(-recipe.HighlightsDelta / 100.0),
            NormZero(recipe.ShadowsDelta / 100.0),
            NormZero(recipe.TintDelta));
    }

    public RecipeOverlay Normalized()
    {
        Validate();
        return new RecipeOverlay(Id, NormZero(Exposure), NormZero(Highlights), NormZero(Shadows), NormZero(Tint));
    }

    public void Validate()
    {
        if (string.IsNullOrEmpty(Id) || Id.Length > 256 || HasControlChars(Id))
            throw new InvalidDataException("Invalid recipe overlay id");
        if (!double.IsFinite(Exposure) || Exposure is < -5.0 or > 5.0)
            throw new InvalidDataException("Invalid recipe overlay exposure");
        if (!double.IsFinite(Highlights) || Highlights is < -1.0 or > 1.0)
            throw new InvalidDataException("Invalid recipe overlay highlights");
        if (!double.IsFinite(Shadows) || Shadows is < -1.0 or > 1.0)
            throw new InvalidDataException("Invalid recipe overlay shadows");
        if (!double.IsFinite(Tint) || Tint is < -150.0 or > 150.0)
            throw new InvalidDataException("Invalid recipe overlay tint");
    }

    public Dictionary<string, object?> ToCanonicalJsonObject()
    {
        var n = Normalized();
        return new Dictionary<string, object?>(StringComparer.Ordinal)
        {
            ["id"] = n.Id,
            ["exposure"] = n.Exposure,
            ["highlights"] = n.Highlights,
            ["shadows"] = n.Shadows,
            ["tint"] = n.Tint
        };
    }

    public Dictionary<string, object?> ToWindowsJsonObject()
    {
        var n = Normalized();
        return new Dictionary<string, object?>(StringComparer.Ordinal)
        {
            ["Id"] = n.Id,
            ["Exposure"] = n.Exposure,
            ["Highlights"] = n.Highlights,
            ["Shadows"] = n.Shadows,
            ["Tint"] = n.Tint
        };
    }

    public static RecipeOverlay? TryParseCanonical(JsonElement element) =>
        TryParse(element, windowsPascalCase: false);

    public static RecipeOverlay? TryParseWindows(JsonElement element) =>
        TryParse(element, windowsPascalCase: true);

    public static RecipeOverlay ParseCanonical(JsonElement element) =>
        TryParseCanonical(element) ?? throw new InvalidDataException("Invalid canonical recipe_overlay");

    private static RecipeOverlay? TryParse(JsonElement element, bool windowsPascalCase)
    {
        if (element.ValueKind != JsonValueKind.Object) return null;
        var kId = windowsPascalCase ? "Id" : "id";
        var kExp = windowsPascalCase ? "Exposure" : "exposure";
        var kHi = windowsPascalCase ? "Highlights" : "highlights";
        var kSh = windowsPascalCase ? "Shadows" : "shadows";
        var kTint = windowsPascalCase ? "Tint" : "tint";
        var count = 0;
        foreach (var _ in element.EnumerateObject()) count++;
        if (count != 5) return null;
        if (!element.TryGetProperty(kId, out var idEl) || idEl.ValueKind != JsonValueKind.String ||
            idEl.GetString() is not { Length: > 0 } id)
            return null;
        if (!TryReadFinite(element, kExp, out var exp) ||
            !TryReadFinite(element, kHi, out var hi) ||
            !TryReadFinite(element, kSh, out var sh) ||
            !TryReadFinite(element, kTint, out var tint))
            return null;
        var overlay = new RecipeOverlay(id, NormZero(exp), NormZero(hi), NormZero(sh), NormZero(tint));
        try
        {
            overlay.Validate();
            return overlay;
        }
        catch (InvalidDataException)
        {
            return null;
        }
    }

    private static bool TryReadFinite(JsonElement obj, string key, out double value)
    {
        value = 0;
        return obj.TryGetProperty(key, out var el) &&
            el.ValueKind == JsonValueKind.Number &&
            el.TryGetDouble(out value) &&
            double.IsFinite(value);
    }

    private static bool HasControlChars(string value)
    {
        foreach (var ch in value)
            if (char.IsControl(ch)) return true;
        return false;
    }
}

public sealed record RecipeHsl(double[] Hue, double[] Saturation, double[] Lightness)
{
    public HslSettings Settings() => Hue.Length == 8 && Saturation.Length == 8 && Lightness.Length == 8
        ? new(Hue.Concat(Saturation).Concat(Lightness).ToArray())
        : throw new InvalidDataException(Loc.Text("配方 HSL 参数无效。"));
}

public sealed record RecipeGrain(
    double Amount = 0,
    double Size = 25,
    double Roughness = 50,
    GrainToneCurve ToneCurve = GrainToneCurve.Legacy,
    GrainFormatPreset FormatPreset = GrainFormatPreset.Custom)
{
    public void Validate()
    {
        foreach (var (value, param) in new[] {
            (Amount, PhotoEffectParameter.GrainAmount),
            (Size, PhotoEffectParameter.GrainSize),
            (Roughness, PhotoEffectParameter.GrainRoughness)
        })
        {
            var spec = PhotoEffectSpec.For(param);
            if (!double.IsFinite(value) || value < spec.Min || value > spec.Max)
                throw new InvalidDataException($"Invalid master recipe grain {param}");
        }
        if (!Enum.IsDefined(ToneCurve) || !Enum.IsDefined(FormatPreset))
            throw new InvalidDataException("Invalid master recipe grain mode");
    }
}

public sealed record RecipeLegacyDefaults(
    double ExposureDelta,
    double ShadowsDelta,
    double HighlightsDelta,
    double ContrastDelta,
    double SaturationDelta,
    double TintDelta);

public sealed record MasterRecipe(string Id, string Name, string Subtitle, string Summary, string? LutFileName,
    double ExposureDelta, double ShadowsDelta, double HighlightsDelta, double ContrastDelta,
    double SaturationDelta, double TintDelta, RecipeHsl Hsl, int SettingsVersion = 3,
    ToneControlsSettings? Tone = null, AtmosphereSettings? Atmosphere = null,
    ColorGradingSettings? Grading = null, ToneCurveSettings? Curve = null,
    string? LegacyLutFileName = null,
    CameraCalibrationSettings? Calibration = null,
    SelectiveColorSettings? SelectiveColor = null,
    FilmOpticsSettings? FilmOptics = null,
    RecipeGrain? Grain = null,
    RecipeLegacyDefaults? LegacyDefaults = null,
    JsonElement? OpticalDiffusion = null,
    JsonElement? FilmEmulsion = null,
    bool Retired = false)
{
    public string? LutFileNameForVersion(int version) =>
        version >= 5 ? LutFileName : (LegacyLutFileName ?? LutFileName);
    public string? LutPathForVersion(int version) =>
        LutFileNameForVersion(version) is { Length: > 0 } name
            ? Path.Combine(AppContext.BaseDirectory, "MasterRecipes", name)
            : null;
    [JsonIgnore] public string? LutPath => LutPathForVersion(SettingsVersion);
    [JsonIgnore] public string? LegacyLutPath =>
        (LegacyLutFileName ?? LutFileName) is { Length: > 0 } name
            ? Path.Combine(AppContext.BaseDirectory, "MasterRecipes", name)
            : null;
    public bool IsLookAvailable(int? version = null) =>
        LutPathForVersion(version ?? SettingsVersion) is not { } path || File.Exists(path);
    [JsonIgnore] public string ArtworkPath => Path.Combine(AppContext.BaseDirectory, "MasterRecipeIcons", Id + ".png");
    public static IReadOnlyList<MasterRecipe> AllIncludingRetired { get; } = Load();
    public static IReadOnlyList<MasterRecipe> All { get; } = Array.AsReadOnly(AllIncludingRetired.Where(r => !r.Retired).ToArray());
    public static MasterRecipe? Find(string? id) => AllIncludingRetired.FirstOrDefault(recipe => recipe.Id == id);
    public static MasterRecipe? FindSelectable(string? id) => All.FirstOrDefault(recipe => recipe.Id == id);
    public void Validate()
    {
        _ = Hsl.Settings();
        if (SettingsVersion is not (3 or 4 or 5 or 6))
            throw new InvalidDataException("Invalid master recipe version or refinements");
        if (LutFileName is { Length: 0 } || LegacyLutFileName is { Length: 0 })
            throw new InvalidDataException("Invalid master recipe LUT file name");
        var hasOpticalDiffusion = OpticalDiffusion is { ValueKind: not (JsonValueKind.Null or JsonValueKind.Undefined) };
        var hasFilmEmulsion = FilmEmulsion is { ValueKind: not (JsonValueKind.Null or JsonValueKind.Undefined) };
        if (SettingsVersion < 6 && (hasOpticalDiffusion || hasFilmEmulsion))
            throw new InvalidDataException("Invalid master recipe analog fields for version");
        if (SettingsVersion == 3)
        {
            if (LutFileName == null || Tone != null || Atmosphere != null || Grading != null || Curve != null ||
                Calibration != null || SelectiveColor != null || FilmOptics != null || Grain != null)
                throw new InvalidDataException("Invalid master recipe version or refinements");
            return;
        }
        if (Tone == null || Atmosphere == null || Grading == null || Curve == null)
            throw new InvalidDataException("Invalid master recipe version or refinements");
        _ = Tone.NativeConfig();
        _ = Atmosphere.NativeConfig();
        _ = Grading.NativeConfig();
        if (SettingsVersion == 4)
        {
            if (LutFileName == null || Calibration != null || SelectiveColor != null || FilmOptics != null || Grain != null)
                throw new InvalidDataException("Invalid master recipe version or refinements");
            return;
        }
        if (LutFileName != null || Calibration == null || SelectiveColor == null || FilmOptics == null || Grain == null)
            throw new InvalidDataException("Invalid master recipe version or refinements");
        Calibration.Validate();
        SelectiveColor.Validate();
        FilmOptics.Validate();
        Grain.Validate();
        if (hasOpticalDiffusion && OpticalDiffusion!.Value.ValueKind != JsonValueKind.Object)
            throw new InvalidDataException("Invalid master recipe opticalDiffusion");
        if (hasFilmEmulsion && FilmEmulsion!.Value.ValueKind != JsonValueKind.Object)
            throw new InvalidDataException("Invalid master recipe filmEmulsion");
    }
    private static IReadOnlyList<MasterRecipe> Load()
    {
        var path = new[] { Path.Combine(AppContext.BaseDirectory, "master-recipes.json"), "Shared/master-recipes.json" }
            .First(File.Exists);
        var recipes = JsonSerializer.Deserialize<MasterRecipe[]>(File.ReadAllText(path),
            new JsonSerializerOptions { PropertyNameCaseInsensitive = true }) ?? throw new InvalidDataException(Loc.Text("配方目录无效。"));
        if (recipes.Length != 14 || recipes.Select(recipe => recipe.Id).Distinct().Count() != recipes.Length)
            throw new InvalidDataException(Loc.Text("配方目录不完整。"));
        foreach (var recipe in recipes) recipe.Validate();
        return Array.AsReadOnly(recipes);
    }
}
