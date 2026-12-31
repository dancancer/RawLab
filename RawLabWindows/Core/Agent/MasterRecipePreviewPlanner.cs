namespace RawLab.Windows;

/// <summary>
/// Recipe-independent photo baseline that determines the rendered pixels of all 14 live master recipe thumbnails.
/// Switching recipes or tweaking recipe-owned tone/color/curve/grading/HSL/strength controls leaves this key unchanged.
/// </summary>
public sealed record MasterRecipePreviewKey(
    string SourceId,
    double? CustomTemperature,
    int ExposureMode,
    ProcessingIdentity Processing,
    X3fMode X3fMode,
    double RawNoiseReduction,
    GeometrySettings Geometry,
    LensSettings Lens,
    bool RawDetail = true,
    CameraInputProfileSettings? InputProfile = null,
    CaptureSharpeningSettings? CaptureSharpening = null,
    double BaseExposure = 0.0,
    double BaseHighlights = 0.0,
    double BaseShadows = 0.0,
    double? CustomTint = null);

public static class MasterRecipePreviewPlanner
{
    public const int ThumbnailLongEdge = 192;
    public const int RefreshDebounceMs = 200;

    private static double NormZero(double v) => v == 0.0 ? 0.0 : v;

    public static MasterRecipePreviewKey? MakeKey(string? sourceId, AdjustmentSnapshot settings, bool isRaw)
    {
        ArgumentNullException.ThrowIfNull(settings);
        if (string.IsNullOrEmpty(sourceId) || settings.HDR is { Mode: HDRMode.Hdr })
            return null;

        var legacy = settings.IsLegacyMasterRecipeActive;
        var exposure = !legacy && settings.Values.Length > (int)Parameter.Exposure
            ? NormZero(settings.Values[(int)Parameter.Exposure]) : 0.0;
        var highlights = !legacy && settings.Values.Length > (int)Parameter.Highlights
            ? NormZero(settings.Values[(int)Parameter.Highlights]) : 0.0;
        var shadows = !legacy && settings.Values.Length > (int)Parameter.Shadows
            ? NormZero(settings.Values[(int)Parameter.Shadows]) : 0.0;
        var temperature = settings.Values.Length > (int)Parameter.Temperature
            ? settings.Values[(int)Parameter.Temperature]
            : 6500.0;
        var tint = settings.Values.Length > (int)Parameter.Tint
            ? settings.Values[(int)Parameter.Tint]
            : 0.0;
        var customTemperature = isRaw
            ? (settings.CameraWhiteBalance ? (double?)null : temperature)
            : (!legacy && temperature != 6500.0 ? temperature : (double?)null);
        var customTint = legacy
            ? (double?)null
            : isRaw
                ? (settings.CameraWhiteBalance ? (double?)null : NormZero(tint))
                : (tint != 0.0 ? NormZero(tint) : (double?)null);

        var processing = ProcessingIdentity.Require(settings.Processing);
        return new MasterRecipePreviewKey(
            SourceId: sourceId,
            CustomTemperature: customTemperature,
            ExposureMode: isRaw ? settings.ExposureMode : 2,
            Processing: processing,
            X3fMode: isRaw ? settings.X3fMode : X3fMode.Legacy,
            RawNoiseReduction: 0.0,
            Geometry: settings.Geometry ?? new GeometrySettings(),
            Lens: isRaw ? (settings.Lens ?? new LensSettings()) : new LensSettings(),
            RawDetail: isRaw && processing.SupportsRawFrontEndV4 ? settings.EffectiveRawDetail : true,
            InputProfile: isRaw && processing.SupportsRawFrontEndV4 ? settings.EffectiveInputProfile : null,
            CaptureSharpening: isRaw && processing.SupportsRawFrontEndV4 ? settings.EffectiveCaptureSharpening : CaptureSharpeningSettings.Default,
            BaseExposure: exposure,
            BaseHighlights: highlights,
            BaseShadows: shadows,
            CustomTint: customTint);
    }

    public static MasterRecipePreviewKey? MakeKey(string? sourceId, Adjustments settings, bool isRaw)
    {
        ArgumentNullException.ThrowIfNull(settings);
        if (string.IsNullOrEmpty(sourceId) || settings.IsHDREditing)
            return null;

        var legacy = settings.IsLegacyMasterRecipeActive;
        var exposure = legacy ? 0.0 : NormZero(settings[Parameter.Exposure]);
        var highlights = legacy ? 0.0 : NormZero(settings[Parameter.Highlights]);
        var shadows = legacy ? 0.0 : NormZero(settings[Parameter.Shadows]);
        var temperature = settings[Parameter.Temperature];
        var tint = settings[Parameter.Tint];
        var customTemperature = isRaw
            ? (settings.CameraWhiteBalance ? (double?)null : temperature)
            : (!legacy && temperature != 6500.0 ? temperature : (double?)null);
        var customTint = legacy
            ? (double?)null
            : isRaw
                ? (settings.CameraWhiteBalance ? (double?)null : NormZero(tint))
                : (tint != 0.0 ? NormZero(tint) : (double?)null);

        var processing = ProcessingIdentity.Require(settings.Processing);
        return new MasterRecipePreviewKey(
            SourceId: sourceId,
            CustomTemperature: customTemperature,
            ExposureMode: isRaw ? settings.ExposureMode : 2,
            Processing: processing,
            X3fMode: isRaw ? settings.X3fMode : X3fMode.Legacy,
            RawNoiseReduction: 0.0,
            Geometry: settings.Geometry,
            Lens: isRaw ? settings.Lens : new LensSettings(),
            RawDetail: isRaw && processing.SupportsRawFrontEndV4 ? settings.RawDetail : true,
            InputProfile: isRaw && processing.SupportsRawFrontEndV4 ? settings.InputProfile : null,
            CaptureSharpening: isRaw && processing.SupportsRawFrontEndV4 ? settings.CaptureSharpening : CaptureSharpeningSettings.Default,
            BaseExposure: exposure,
            BaseHighlights: highlights,
            BaseShadows: shadows,
            CustomTint: customTint);
    }

    /// <summary>
    /// Builds lightweight thumbnail render settings for one master recipe on top of the photo's recipe-independent baseline.
    /// Keeps RAW decode parameters (ExposureMode, Processing, X3fMode, custom WB temperature, Geometry, Lens) intact
    /// while stripping heavy/unrelated user post-stages (HDR, AI/wavelet/chroma denoise, sharpening, local masks,
    /// spot heal, point color, selective color, calibration, B&amp;W mixer, film optics, Analog optical diffusion /
    /// film emulsion, and photo effects) before applying the recipe's own v5 parameters.
    /// </summary>
    public static Adjustments BuildPreviewSettings(Adjustments baseSettings, MasterRecipe recipe, bool isRaw = true)
    {
        ArgumentNullException.ThrowIfNull(baseSettings);
        ArgumentNullException.ThrowIfNull(recipe);

        var result = baseSettings.Clone();
        result.HDR = null;
        result.HDRCameraAIEnabled = false;
        result.ProRAWDecodeVersion = null;
        result.AIDenoiseEnabled = false;
        result.Denoise = new DenoiseSettings();
        result.DisplayChromaDenoise = 0;
        result.Set(Parameter.Sharpening, 0);
        result.Set(Parameter.ToneCurve, 0);
        result.SharpenV2 = new SharpenV2Settings();
        result.LocalMasks = new LocalMaskStackSettings();
        result.SpotHeal = new SpotHealSettings();
        result.PointColor = new PointColorSettings();
        result.SelectiveColor = new SelectiveColorSettings();
        result.Calibration = new CameraCalibrationSettings();
        result.BwMixer = new BwMixerSettings();
        result.FilmOptics = new FilmOpticsSettings();
        result.OpticalDiffusionJson = null;
        result.FilmEmulsionJson = null;
        result.Effects = new PhotoEffectsSettings();
        result.ToneControls = new ToneControlsSettings();
        result.Atmosphere = new AtmosphereSettings();
        result.ColorGrading = new ColorGradingSettings();
        result.Curve = new ToneCurveSettings();
        result.ApplyMasterRecipe(recipe, isRaw);
        return result;
    }
}

/// <summary>
/// Pure state/generation tracker for one photo's 14 live master-recipe thumbnails.
/// Clears immediately on photo switch / HDR / memory pressure and rejects stale out-of-order completions.
/// </summary>
public sealed class MasterRecipePreviewCache<TImage> where TImage : class
{
    private readonly Dictionary<string, TImage> images = new(StringComparer.Ordinal);

    public MasterRecipePreviewKey? Key { get; private set; }
    public ulong Generation { get; private set; }
    public int Count => images.Count;
    public IReadOnlyDictionary<string, TImage> Images => images;

    public bool TryGetImage(string recipeId, out TImage? image) =>
        images.TryGetValue(recipeId, out image);

    public bool IsComplete(IReadOnlyList<MasterRecipe> recipes)
    {
        ArgumentNullException.ThrowIfNull(recipes);
        if (Key == null || images.Count < recipes.Count) return false;
        for (var i = 0; i < recipes.Count; i++)
        {
            if (!images.ContainsKey(recipes[i].Id))
                return false;
        }
        return true;
    }

    public bool Clear()
    {
        var hadContent = Key != null || images.Count > 0;
        unchecked { Generation++; }
        Key = null;
        images.Clear();
        images.TrimExcess();
        return hadContent;
    }

    public ulong CancelInFlight()
    {
        unchecked { Generation++; }
        return Generation;
    }

    public (ulong Generation, IReadOnlyList<MasterRecipe> Pending, bool ResetPrevious)? Prepare(
        MasterRecipePreviewKey? nextKey,
        IReadOnlyList<MasterRecipe>? recipes = null)
    {
        recipes ??= MasterRecipe.All;
        if (nextKey == null)
        {
            Clear();
            return null;
        }

        var resetPrevious = false;
        if (Key != nextKey)
        {
            var sourceChanged = Key != null && !string.Equals(Key.SourceId, nextKey.SourceId, StringComparison.Ordinal);
            resetPrevious = Key != null || images.Count > 0;
            Key = nextKey;
            images.Clear();
            if (sourceChanged)
                images.TrimExcess();
        }

        var pending = new List<MasterRecipe>(recipes.Count);
        for (var i = 0; i < recipes.Count; i++)
        {
            var recipe = recipes[i];
            if (!images.ContainsKey(recipe.Id))
                pending.Add(recipe);
        }

        if (pending.Count == 0)
            return null;

        unchecked { Generation++; }
        return (Generation, pending, resetPrevious);
    }

    public bool Accept(TImage image, string recipeId, ulong generation, MasterRecipePreviewKey key)
    {
        ArgumentNullException.ThrowIfNull(image);
        if (Generation != generation || Key != key)
            return false;
        images[recipeId] = image;
        return true;
    }
}
