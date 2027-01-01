namespace RawLab.Windows;

internal static partial class ParamsBinaryTlv
{
    private readonly record struct ResolvedSdrMasterRecipe(
        uint WbMode,
        float WbTemp,
        float WbTint,
        bool Active,
        float Strength,
        bool CustomWb,
        float TempKelvin,
        float Tint,
        bool StacksBase,
        float ExposureDeltaEv,
        float HighlightsDelta,
        float ShadowsDelta,
        float TintDelta,
        double BaseScale,
        double StyleScale,
        bool RasterRelativeActive);

    internal sealed partial record SdrSnapshot
    {
        private static float NormZero(float v) => v == 0.0f ? 0.0f : v;

        private static ResolvedSdrMasterRecipe ResolveMasterRecipeTlv(Adjustments settings, bool isRaster)
        {
            var isOverlay = settings.IsOverlayRecipeActive;
            var isLegacyRecipe = settings.IsLegacyMasterRecipeActive;
            var baseScale = isLegacyRecipe ? settings[Parameter.Strength] : 1.0;
            var styleScale = settings.MasterRecipeID == null ? 1.0 : settings[Parameter.Strength];
            var rasterRelativeActive = isRaster && !isLegacyRecipe &&
                (settings[Parameter.Temperature] != 6500 || settings[Parameter.Tint] != 0);

            uint wbMode;
            float wbTemp;
            float wbTint;
            bool masterActive = false;
            float masterStrength = 1.0f;
            bool masterCustomWb = false;
            float masterTemp = 6500.0f;
            float masterTint = 0.0f;
            bool stacksBase = false;
            float expDelta = 0.0f;
            float hiDelta = 0.0f;
            float shDelta = 0.0f;
            float tintDelta = 0.0f;

            if (isRaster)
            {
                if (rasterRelativeActive)
                {
                    wbMode = WbModeRasterRelative;
                    wbTemp = (float)settings[Parameter.Temperature];
                    wbTint = (float)settings[Parameter.Tint];
                }
                else
                {
                    wbMode = WbModeAsShot;
                    wbTemp = 6500.0f;
                    wbTint = 0.0f;
                }
                if (isOverlay)
                {
                    var ov = settings.RecipeOverlay!.Normalized();
                    masterActive = true;
                    masterStrength = (float)Math.Clamp(settings[Parameter.Strength], 0.0, 2.0);
                    stacksBase = true;
                    expDelta = NormZero((float)ov.Exposure);
                    hiDelta = NormZero((float)ov.Highlights);
                    shDelta = NormZero((float)ov.Shadows);
                    tintDelta = NormZero((float)ov.Tint);
                }
            }
            else if (isOverlay)
            {
                var customWb = !settings.CameraWhiteBalance;
                var ov = settings.RecipeOverlay!.Normalized();
                wbMode = customWb ? WbModeCustom : WbModeAsShot;
                wbTemp = customWb ? (float)settings[Parameter.Temperature] : 6500.0f;
                wbTint = customWb ? (float)settings[Parameter.Tint] : 0.0f;
                masterActive = true;
                masterStrength = (float)Math.Clamp(settings[Parameter.Strength], 0.0, 2.0);
                masterCustomWb = customWb;
                masterTemp = customWb ? (float)settings[Parameter.Temperature] : 6500.0f;
                masterTint = 0.0f;
                stacksBase = true;
                expDelta = NormZero((float)ov.Exposure);
                hiDelta = NormZero((float)ov.Highlights);
                shDelta = NormZero((float)ov.Shadows);
                tintDelta = NormZero((float)ov.Tint);
            }
            else if (isLegacyRecipe)
            {
                var customWb = !settings.CameraWhiteBalance;
                var strength = Math.Clamp(settings[Parameter.Strength], 0.0, 2.0);
                var tint = settings[Parameter.Tint];
                wbMode = WbModeAsShot;
                wbTemp = 6500.0f;
                wbTint = 0.0f;
                masterActive = true;
                masterStrength = (float)strength;
                masterCustomWb = customWb;
                masterTemp = customWb ? (float)settings[Parameter.Temperature] : 6500.0f;
                masterTint = (!customWb && (strength == 0.0 || tint == 0.0)) ? 0.0f : (float)tint;
            }
            else if (!settings.CameraWhiteBalance)
            {
                wbMode = WbModeCustom;
                wbTemp = (float)settings[Parameter.Temperature];
                wbTint = (float)settings[Parameter.Tint];
            }
            else
            {
                wbMode = WbModeAsShot;
                wbTemp = 6500.0f;
                wbTint = 0.0f;
            }

            return new ResolvedSdrMasterRecipe(
                wbMode, wbTemp, wbTint,
                masterActive, masterStrength, masterCustomWb, masterTemp, masterTint,
                stacksBase, expDelta, hiDelta, shDelta, tintDelta,
                baseScale, styleScale, rasterRelativeActive);
        }

        private void AppendMasterRecipeOverlayFull(FrameBuilder fb)
        {
            if (MasterRecipeStacksBase || MasterRecipeExposureDeltaEv != 0.0f ||
                MasterRecipeHighlightsDelta != 0.0f || MasterRecipeShadowsDelta != 0.0f ||
                MasterRecipeTintDelta != 0.0f)
            {
                fb.AddBool(Tag.MasterRecipeStacksBase, MasterRecipeStacksBase);
                fb.AddF32(Tag.MasterRecipeExposureDeltaEv, NormZero(MasterRecipeExposureDeltaEv));
                fb.AddF32(Tag.MasterRecipeHighlightsDelta, NormZero(MasterRecipeHighlightsDelta));
                fb.AddF32(Tag.MasterRecipeShadowsDelta, NormZero(MasterRecipeShadowsDelta));
                fb.AddF32(Tag.MasterRecipeTintDelta, NormZero(MasterRecipeTintDelta));
            }
        }

        private void AppendMasterRecipeOverlayPatch(FrameBuilder fb, SdrSnapshot prev)
        {
            if (MasterRecipeStacksBase != prev.MasterRecipeStacksBase)
                fb.AddBool(Tag.MasterRecipeStacksBase, MasterRecipeStacksBase);
            if (MasterRecipeExposureDeltaEv != prev.MasterRecipeExposureDeltaEv)
                fb.AddF32(Tag.MasterRecipeExposureDeltaEv, NormZero(MasterRecipeExposureDeltaEv));
            if (MasterRecipeHighlightsDelta != prev.MasterRecipeHighlightsDelta)
                fb.AddF32(Tag.MasterRecipeHighlightsDelta, NormZero(MasterRecipeHighlightsDelta));
            if (MasterRecipeShadowsDelta != prev.MasterRecipeShadowsDelta)
                fb.AddF32(Tag.MasterRecipeShadowsDelta, NormZero(MasterRecipeShadowsDelta));
            if (MasterRecipeTintDelta != prev.MasterRecipeTintDelta)
                fb.AddF32(Tag.MasterRecipeTintDelta, NormZero(MasterRecipeTintDelta));
        }
    }
}
