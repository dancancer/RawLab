namespace RawLab.Windows;

internal static partial class CanonicalEditRecipe
{
    private static (WhiteBalancePayload WhiteBalance, MasterRecipePayload? MasterRecipe, double BaseScale, double StyleScale, bool RasterRelativeActive)
        ResolveWbAndMasterRecipe(Adjustments settings, bool isRaster, bool includeSessionState)
    {
        var isOverlay = settings.IsOverlayRecipeActive;
        var isLegacyRecipe = settings.IsLegacyMasterRecipeActive;
        var baseScale = isLegacyRecipe ? settings[Parameter.Strength] : 1.0;
        var styleScale = settings.MasterRecipeID == null ? 1.0 : settings[Parameter.Strength];

        var rasterRelativeActive = isRaster && !isLegacyRecipe &&
            (settings[Parameter.Temperature] != 6500 || settings[Parameter.Tint] != 0);
        if (rasterRelativeActive &&
            (!double.IsFinite(settings[Parameter.Temperature]) || settings[Parameter.Temperature] is < 2000 or > 50000 ||
             !double.IsFinite(settings[Parameter.Tint]) || settings[Parameter.Tint] is < -150 or > 150))
            throw new ArgumentOutOfRangeException(nameof(settings), "Invalid raster relative white balance");

        WhiteBalancePayload whiteBalance;
        MasterRecipePayload? masterRecipe = null;
        if (isRaster)
        {
            whiteBalance = rasterRelativeActive
                ? new WhiteBalancePayload("relative", RelativeTemperature: settings[Parameter.Temperature], RelativeTint: settings[Parameter.Tint])
                : new WhiteBalancePayload("none");
            if (includeSessionState && isOverlay)
            {
                var ov = settings.RecipeOverlay!.Normalized();
                masterRecipe = new MasterRecipePayload(
                    Active: true,
                    Strength: Math.Clamp(settings[Parameter.Strength], 0.0, 2.0),
                    CustomWb: false,
                    TemperatureKelvin: 6500.0,
                    Tint: 0.0,
                    UncalibratedFallback: "error",
                    StacksBase: true,
                    ExposureDeltaEv: ov.Exposure,
                    HighlightsDelta: ov.Highlights,
                    ShadowsDelta: ov.Shadows,
                    TintDelta: ov.Tint);
            }
        }
        else if (includeSessionState && isOverlay)
        {
            var customWb = !settings.CameraWhiteBalance;
            var ov = settings.RecipeOverlay!.Normalized();
            whiteBalance = customWb
                ? new WhiteBalancePayload("temperature", TemperatureKelvin: settings[Parameter.Temperature], Tint: settings[Parameter.Tint])
                : new WhiteBalancePayload("camera");
            masterRecipe = new MasterRecipePayload(
                Active: true,
                Strength: Math.Clamp(settings[Parameter.Strength], 0.0, 2.0),
                CustomWb: customWb,
                TemperatureKelvin: customWb ? settings[Parameter.Temperature] : 6500.0,
                Tint: 0.0,
                UncalibratedFallback: "error",
                StacksBase: true,
                ExposureDeltaEv: ov.Exposure,
                HighlightsDelta: ov.Highlights,
                ShadowsDelta: ov.Shadows,
                TintDelta: ov.Tint);
        }
        else if (includeSessionState && isLegacyRecipe)
        {
            var customWb = !settings.CameraWhiteBalance;
            var strength = Math.Clamp(settings[Parameter.Strength], 0.0, 2.0);
            var tint = settings[Parameter.Tint];
            whiteBalance = new WhiteBalancePayload("camera");
            masterRecipe = new MasterRecipePayload(
                Active: true,
                Strength: strength,
                CustomWb: customWb,
                TemperatureKelvin: customWb ? settings[Parameter.Temperature] : 6500.0,
                Tint: (!customWb && (strength == 0.0 || tint == 0.0)) ? 0.0 : tint,
                UncalibratedFallback: "error");
        }
        else if (includeSessionState && !settings.CameraWhiteBalance)
        {
            whiteBalance = new WhiteBalancePayload("temperature", TemperatureKelvin: settings[Parameter.Temperature], Tint: settings[Parameter.Tint]);
        }
        else
        {
            whiteBalance = new WhiteBalancePayload("camera");
        }

        return (whiteBalance, masterRecipe, baseScale, styleScale, rasterRelativeActive);
    }
}
