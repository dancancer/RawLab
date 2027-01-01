using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "WpfModel")]
[Trait("Suite", "editor-shell")]
public sealed class MasterRecipeV6WpfTests
{
    private static void Pump(Dispatcher dispatcher, int ms = 60)
    {
        var frame = new DispatcherFrame();
        var timer = new DispatcherTimer(DispatcherPriority.Background, dispatcher) { Interval = TimeSpan.FromMilliseconds(ms) };
        timer.Tick += (_, _) => { timer.Stop(); frame.Continue = false; };
        timer.Start();
        Dispatcher.PushFrame(frame);
    }

    private static void PumpUntil(Dispatcher dispatcher, Func<bool> condition, int timeoutMs = 15000)
    {
        var deadline = DateTime.UtcNow.AddMilliseconds(timeoutMs);
        while (!condition() && DateTime.UtcNow < deadline)
            Pump(dispatcher, 40);
    }

    private static string CreateSyntheticTestPhoto(string dir, string name = "synthetic-v6-test.png")
    {
        const int w = 640, h = 420;
        var pixels = new byte[w * h * 3];
        for (var y = 0; y < h; y++)
        {
            for (var x = 0; x < w; x++)
            {
                var p = (y * w + x) * 3;
                var fx = x / (double)(w - 1);
                var fy = y / (double)(h - 1);
                // Sky gradient top half, warm architectural/landscape bands bottom half.
                if (fy < 0.52)
                {
                    pixels[p] = (byte)Math.Clamp(60 + fx * 110 + fy * 70, 0, 255);
                    pixels[p + 1] = (byte)Math.Clamp(115 + fx * 55 + fy * 80, 0, 255);
                    pixels[p + 2] = (byte)Math.Clamp(185 + (1 - fy) * 55, 0, 255);
                }
                else
                {
                    var band = ((x / 40 + y / 40) % 2 == 0) ? 18 : -12;
                    pixels[p] = (byte)Math.Clamp(120 + fx * 70 + band, 0, 255);
                    pixels[p + 1] = (byte)Math.Clamp(98 + (1 - fy) * 65 + band, 0, 255);
                    pixels[p + 2] = (byte)Math.Clamp(72 + (1 - fx) * 40 + band, 0, 255);
                }
            }
        }
        var bmp = BitmapSource.Create(w, h, 96, 96, PixelFormats.Rgb24, null, pixels, w * 3);
        var path = Path.Combine(dir, name);
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var stream = File.Create(path);
        enc.Save(stream);
        return path;
    }

    private static void SaveWindowScreenshot(MainWindow window, string outputPath)
    {
        window.UpdateLayout();
        Pump(window.Dispatcher, 120);
        var root = (FrameworkElement)window.Content;
        var width = Math.Max(1, (int)Math.Round(root.ActualWidth));
        var height = Math.Max(1, (int)Math.Round(root.ActualHeight));
        var rtb = new RenderTargetBitmap(width, height, 96, 96, PixelFormats.Pbgra32);
        rtb.Render(root);
        Directory.CreateDirectory(Path.GetDirectoryName(outputPath)!);
        var encoder = new PngBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(rtb));
        using var stream = File.Create(outputPath);
        encoder.Save(stream);
    }

    [Fact]
    public void MasterRecipePanel_V6OverlayApplyFromOriginalUndoAndRetirementWorkInMainWindow() => WpfTestHost.Run(() =>
    {
        Loc.Initialize("zh-Hans");
        var tempDir = Path.Combine(Path.GetTempPath(), "rawlab-win-v6-wpf-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempDir);
        var photo = CreateSyntheticTestPhoto(tempDir);

        var window = TestWindowState.CreateIsolatedWindow(tempDir, width: 1280, height: 860);
        window.GpuMode.SelectedIndex = 1; // CPU deterministic in headless/VM runs
        window.Show();
        try
        {
            // 13 selectable recipes + 1 neutral button = 14; cinestill_800t is absent.
            Assert.Equal(14, window.RecipeButtons.Count);
            Assert.False(window.RecipeButtons.ContainsKey("cinestill_800t"));

            window.OpenFile(photo);
            PumpUntil(window.Dispatcher, () => window.CurrentFile == photo && window.CurrentResult != null && !window.SchedulerBusy);

            // Open the Master Recipe panel.
            window.SelectToolForTests(EditorAdjustmentTool.MasterRecipe);
            window.RefreshControlsForTests();
            Pump(window.Dispatcher, 300);

            var applyBtn = window.ApplyRecipeFromOriginalButtonForTests;
            Assert.Equal("recipe.applyFromOriginal", AutomationProperties.GetAutomationId(applyBtn));
            Assert.Equal(Loc.Text("从原片套用"), applyBtn.Content?.ToString());
            Assert.Equal(Loc.Text("把曝光、色温、色调、高光和阴影恢复到原片，再套用当前配方"), applyBtn.ToolTip?.ToString());

            // State 1: no recipe selected -> button disabled.
            Assert.Null(window.Settings.MasterRecipeID);
            Assert.False(applyBtn.IsEnabled);

            var screenshotDir = Environment.GetEnvironmentVariable("RAWLAB_V6_SCREENSHOT_DIR");
            if (!string.IsNullOrWhiteSpace(screenshotDir))
                SaveWindowScreenshot(window, Path.Combine(screenshotDir, "01-no-recipe.png"));

            // Apply non-zero base adjustments on raster photo.
            window.Settings.Set(Parameter.Exposure, 0.45);
            window.Settings.Set(Parameter.Highlights, -0.25);
            window.Settings.Set(Parameter.Shadows, 0.30);
            window.Settings.SetRelativeWhiteBalance(5400, 12);
            window.MarkEditedForTests();
            window.RefreshControlsForTests();
            PumpUntil(window.Dispatcher, () => !window.SchedulerBusy);

            // Still no recipe -> button disabled.
            Assert.False(applyBtn.IsEnabled);

            // Select an active v6 recipe via its tile button -> base values preserved, button enabled.
            var recipe = MasterRecipe.All.First(r => r.ExposureDelta != 0 && r.TintDelta != 0);
            window.RecipeButtons[recipe.Id].RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            PumpUntil(window.Dispatcher, () => !window.SchedulerBusy);

            Assert.Equal(recipe.Id, window.Settings.MasterRecipeID);
            Assert.Equal(6, window.Settings.MasterRecipeSettingsVersion);
            Assert.Equal(RecipeOverlay.FromRecipe(recipe), window.Settings.RecipeOverlay);
            Assert.Equal(0.45, window.Settings[Parameter.Exposure], 6);
            Assert.Equal(-0.25, window.Settings[Parameter.Highlights], 6);
            Assert.Equal(0.30, window.Settings[Parameter.Shadows], 6);
            Assert.Equal(5400, window.Settings[Parameter.Temperature], 6);
            Assert.Equal(12, window.Settings[Parameter.Tint], 6);
            Assert.True(applyBtn.IsEnabled);

            // Raster WB editor stays unlocked when a v6 recipe is active.
            window.SelectToolForTests(EditorAdjustmentTool.WhiteBalance);
            window.RefreshControlsForTests();
            Assert.True(window.WhiteBalanceCategory.IsEnabled);
            Assert.True(window.WhiteBalanceEditor.IsEnabled);

            // Return to MasterRecipe panel for screenshot 2.
            window.SelectToolForTests(EditorAdjustmentTool.MasterRecipe);
            window.RefreshControlsForTests();
            PumpUntil(window.Dispatcher, () => !window.SchedulerBusy);
            if (!string.IsNullOrWhiteSpace(screenshotDir))
                SaveWindowScreenshot(window, Path.Combine(screenshotDir, "02-recipe-with-base.png"));

            // Click "从原片套用" -> resets 5 base values, reapplies current recipe, disables button, 1 undo step.
            applyBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            PumpUntil(window.Dispatcher, () => !window.SchedulerBusy);

            Assert.Equal(recipe.Id, window.Settings.MasterRecipeID);
            Assert.Equal(0.0, window.Settings[Parameter.Exposure], 6);
            Assert.Equal(0.0, window.Settings[Parameter.Highlights], 6);
            Assert.Equal(0.0, window.Settings[Parameter.Shadows], 6);
            Assert.Equal(6500, window.Settings[Parameter.Temperature], 6);
            Assert.Equal(0.0, window.Settings[Parameter.Tint], 6);
            Assert.False(applyBtn.IsEnabled);

            if (!string.IsNullOrWhiteSpace(screenshotDir))
                SaveWindowScreenshot(window, Path.Combine(screenshotDir, "03-after-apply-from-original.png"));

            // Undo reverts "从原片套用" in a single step back to the non-zero base values.
            window.RunPhotoHistoryForTests(undo: true);
            PumpUntil(window.Dispatcher, () => !window.SchedulerBusy);
            Assert.Equal(recipe.Id, window.Settings.MasterRecipeID);
            Assert.Equal(0.45, window.Settings[Parameter.Exposure], 6);
            Assert.Equal(5400, window.Settings[Parameter.Temperature], 6);
            Assert.True(applyBtn.IsEnabled);

            // Retired recipe on an existing record disables "从原片套用".
            var legacyRetiredSnap = window.Settings.Capture() with
            {
                MasterRecipeID = "cinestill_800t",
                MasterRecipeSettingsVersion = 5,
                RecipeOverlay = null
            };
            window.Settings = Adjustments.FromSnapshot(legacyRetiredSnap);
            window.RefreshControlsForTests();
            Assert.False(applyBtn.IsEnabled);
        }
        finally
        {
            window.Close();
            try { Directory.Delete(tempDir, recursive: true); } catch { }
        }
    });
}
