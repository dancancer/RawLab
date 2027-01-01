using System.IO;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;

internal static class MasterRecipeChecks
{
    internal static void Run(string repo, string raw)
    {
        static byte[] Pixels(BitmapSource image) {
            var data = new byte[image.PixelWidth * image.PixelHeight * 4];
            new FormatConvertedBitmap(image, PixelFormats.Bgra32, null, 0).CopyPixels(data, image.PixelWidth * 4, 0);
            return data;
        }
        static void Check(bool value, string name) { if (!value) throw new Exception(name); Console.WriteLine("PASS " + name); }
        using var cpu = new RenderEngine(0);
        using var auto = new RenderEngine(1);
        var neutral = cpu.Render(raw, new(), null, 256, statistics: false, clipping: false)!;
        var camera = neutral.WhiteBalance!.Value;
        foreach (var recipe in MasterRecipe.All) {
            Check(recipe.IsLookAvailable() && recipe.LegacyLutPath != null && File.Exists(recipe.LegacyLutPath) && File.Exists(recipe.ArtworkPath),
                recipe.Id + " bundled assets");
            var lut = recipe.LutPathForVersion(recipe.SettingsVersion);
            var current = new Adjustments(); current.ApplyMasterRecipe(recipe);
            current.Hsl = current.Hsl.WithValue(0, 7, 37);
            foreach (var strength in new[] { 0.0, .5, 1, 2 }) {
                current.Set(Parameter.Strength, strength);
                var manual = new Adjustments(); manual.ResolveWhiteBalance(camera);
                manual.Set(Parameter.Strength, strength);
                var overlay = current.RecipeOverlay;
                if (overlay != null) {
                    manual.Set(Parameter.Exposure, Math.Clamp(current[Parameter.Exposure] + overlay.Exposure * strength, -5, 5));
                    manual.Set(Parameter.Highlights, Math.Clamp(current[Parameter.Highlights] + overlay.Highlights * strength, -1, 1));
                    manual.Set(Parameter.Shadows, Math.Clamp(current[Parameter.Shadows] + overlay.Shadows * strength, -1, 1));
                    if (strength != 0 && overlay.Tint != 0)
                        manual.Set(Parameter.Tint, Math.Clamp(camera.Tint + overlay.Tint * strength, -150, 150));
                } else {
                    foreach (var parameter in new[] { Parameter.Exposure, Parameter.Highlights, Parameter.Shadows })
                        manual.Set(parameter, current[parameter] * strength);
                    if (strength != 0) manual.Set(Parameter.Tint, Math.Clamp(camera.Tint + current[Parameter.Tint] * strength, -150, 150));
                }
                foreach (var parameter in new[] { Parameter.Contrast, Parameter.Saturation })
                    manual.Set(parameter, 1.0 + (current[parameter] - 1.0) * strength);
                manual.Hsl = current.RenderHsl;
                manual.ToneControls = current.RenderToneControls;
                manual.Atmosphere = current.RenderAtmosphere;
                manual.ColorGrading = current.RenderGrading;
                manual.Curve = current.RenderCurve;
                manual.Calibration = current.RenderCalibration;
                manual.SelectiveColor = current.RenderSelectiveColor;
                manual.FilmOptics = current.RenderFilmOptics;
                manual.Effects = current.RenderEffects;
                manual.OpticalDiffusionJson = current.RenderOpticalDiffusion()?.GetRawText();
                manual.FilmEmulsionJson = current.RenderFilmEmulsion()?.GetRawText();
                var actual = Pixels(cpu.Render(raw, current, lut, 256, statistics: false, clipping: false)!.Image);
                var expected = Pixels(cpu.Render(raw, manual, lut, 256, statistics: false, clipping: false)!.Image);
                Check(actual.SequenceEqual(expected), recipe.Id + " " + strength + " explicit manual parity");
                var automatic = Pixels(auto.Render(raw, current, lut, 256, statistics: false, clipping: false)!.Image);
                Check(actual.Zip(automatic, (a, b) => Math.Abs(a - b)).Max() <= 2, recipe.Id + " Auto/CPU parity");
                if (strength == 0) {
                    Check(actual.SequenceEqual(Pixels(neutral.Image)), recipe.Id + " zero neutral");
                    var legacyCpu = Pixels(cpu.Render(raw, new(), recipe.LegacyLutPath, 256, statistics: false, clipping: false)!.Image);
                    var legacyAuto = Pixels(auto.Render(raw, new(), recipe.LegacyLutPath, 256, statistics: false, clipping: false)!.Image);
                    Check(legacyCpu.Zip(legacyAuto, (a, b) => Math.Abs(a - b)).Max() <= 2, recipe.Id + " legacy LUT Auto/CPU parity");
                }
            }
        }
        Console.WriteLine("PASS all thirteen Windows master recipes on actual RAW");
    }
}
