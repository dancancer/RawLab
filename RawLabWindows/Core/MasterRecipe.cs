using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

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
    RecipeLegacyDefaults? LegacyDefaults = null)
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
    public static IReadOnlyList<MasterRecipe> All { get; } = Load();
    public static MasterRecipe? Find(string? id) => All.FirstOrDefault(recipe => recipe.Id == id);
    public void Validate()
    {
        _ = Hsl.Settings();
        if (SettingsVersion is not (3 or 4 or 5))
            throw new InvalidDataException("Invalid master recipe version or refinements");
        if (LutFileName is { Length: 0 } || LegacyLutFileName is { Length: 0 })
            throw new InvalidDataException("Invalid master recipe LUT file name");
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
