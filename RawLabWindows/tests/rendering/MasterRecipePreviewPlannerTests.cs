using System.Collections.Concurrent;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class MasterRecipePreviewPlannerTests
{
    private static BitmapSource CreateSolidBitmap(byte r, byte g, byte b, int width = 32, int height = 20)
    {
        var stride = width * 4;
        var pixels = new byte[stride * height];
        for (var i = 0; i < pixels.Length; i += 4)
        {
            pixels[i] = b;
            pixels[i + 1] = g;
            pixels[i + 2] = r;
            pixels[i + 3] = 255;
        }
        var bitmap = BitmapSource.Create(width, height, 96, 96, PixelFormats.Bgra32, null, pixels, stride);
        bitmap.Freeze();
        return bitmap;
    }

    [Fact]
    public void Constants_MatchCrossPlatformDesignContract()
    {
        Assert.Equal(192, MasterRecipePreviewPlanner.ThumbnailLongEdge);
        Assert.Equal(200, MasterRecipePreviewPlanner.RefreshDebounceMs);
    }

    [Fact]
    public void MakeKey_ReturnsNullForEmptySourceOrHdrMode()
    {
        var sdr = new Adjustments();
        Assert.Null(MasterRecipePreviewPlanner.MakeKey(null, sdr.Capture(), isRaw: true));
        Assert.Null(MasterRecipePreviewPlanner.MakeKey("", sdr.Capture(), isRaw: true));
        Assert.Null(MasterRecipePreviewPlanner.MakeKey(null, sdr, isRaw: true));
        Assert.Null(MasterRecipePreviewPlanner.MakeKey("", sdr, isRaw: false));

        var hdr = new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Hdr } };
        Assert.Null(MasterRecipePreviewPlanner.MakeKey("photo.ARW", hdr.Capture(), isRaw: true));
        Assert.Null(MasterRecipePreviewPlanner.MakeKey("photo.ARW", hdr, isRaw: true));
        Assert.Null(MasterRecipePreviewPlanner.MakeKey("photo.HEIC", hdr.Capture(), isRaw: false));
        Assert.Null(MasterRecipePreviewPlanner.MakeKey("photo.HEIC", hdr, isRaw: false));

        // Dormant HDR record in SDR mode remains eligible for live master recipe thumbnails.
        var dormantHdr = new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Sdr } };
        Assert.NotNull(MasterRecipePreviewPlanner.MakeKey("photo.HEIC", dormantHdr.Capture(), isRaw: false));
        Assert.NotNull(MasterRecipePreviewPlanner.MakeKey("photo.HEIC", dormantHdr, isRaw: false));
    }

    [Fact]
    public void MakeKey_IsInvariantAcrossRecipeSwitchAndNonBaselineEdits()
    {
        var baseline = new Adjustments();
        baseline.ResolveWhiteBalance((5400, 8));
        var expectedKey = MasterRecipePreviewPlanner.MakeKey("photo.ARW", baseline.Capture(), isRaw: true);
        Assert.NotNull(expectedKey);
        Assert.Equal(expectedKey, MasterRecipePreviewPlanner.MakeKey("photo.ARW", baseline, isRaw: true));
        Assert.Null(expectedKey!.CustomTemperature);

        var edited = baseline.Clone();
        edited.ApplyMasterRecipe(MasterRecipe.All[0]);
        Assert.Equal(expectedKey, MasterRecipePreviewPlanner.MakeKey("photo.ARW", edited.Capture(), isRaw: true));
        Assert.Equal(expectedKey, MasterRecipePreviewPlanner.MakeKey("photo.ARW", edited, isRaw: true));

        edited.ApplyMasterRecipe(MasterRecipe.All[7]);
        edited.Set(Parameter.Strength, 0.4);
        edited.Set(Parameter.Exposure, 1.25);
        edited.Set(Parameter.Contrast, 1.3);
        edited.Set(Parameter.Shadows, 0.5);
        edited.Set(Parameter.Highlights, -0.4);
        edited.Set(Parameter.Saturation, 1.2);
        edited.Set(Parameter.Sharpening, 0.6);
        edited.Hsl = edited.Hsl.WithValue(0, 2, 24);
        edited.Curve = new ToneCurveSettings(ToneCurveMode.Custom, [new(0, 0), new(0.25, 0.2), new(0.75, 0.85), new(1, 1)]);
        edited.ColorGrading = new ColorGradingSettings
        {
            Shadows = new ColorGradingWheel(210, 12),
            Midtones = new ColorGradingWheel(40, 6),
            Highlights = new ColorGradingWheel(30, 8)
        };
        edited.Atmosphere = new AtmosphereSettings(Clarity: 25, Dehaze: 15, Texture: 10);
        edited.ToneControls = new ToneControlsSettings(BlackPoint: -15, WhitePoint: 20, Vibrance: 18);
        edited.Calibration = new CameraCalibrationSettings(ShadowTint: 12, RedHue: -8, BlueSaturation: 14);
        edited.SelectiveColor = new SelectiveColorSettings(
            SelectiveColorMethod.Absolute,
            new SelectiveColorBands { Reds = new SelectiveColorBand(Cyan: 10, Yellow: -12) });
        edited.FilmOptics = new FilmOpticsSettings(HalationAmount: 45, BloomAmount: 30);
        edited.Effects = new PhotoEffectsSettings(VignetteAmount: -25, GrainAmount: 20);
        edited.PointColor = new PointColorSettings([new PointColorSwatch(SrcHue: 30, HueShift: 10)]);
        edited.BwMixer = new BwMixerSettings(true, new BwMixerWeights(Red: 20));
        edited.Denoise = DenoiseSettings.Clean;
        edited.DisplayChromaDenoise = 2;
        edited.AIDenoiseEnabled = true;
        edited.SharpenV2 = new SharpenV2Settings(LuminanceV2: true, Radius: 1.8, Detail: 50, Masking: 35);
        edited.LocalMasks = new LocalMaskStackSettings([new LocalMaskLayer(id: "m1", name: "Sky")]);
        edited.SpotHeal = new SpotHealSettings([new SpotHealItem(id: "s1")]);

        Assert.Equal(expectedKey, MasterRecipePreviewPlanner.MakeKey("photo.ARW", edited.Capture(), isRaw: true));
        Assert.Equal(expectedKey, MasterRecipePreviewPlanner.MakeKey("photo.ARW", edited, isRaw: true));
    }

    [Fact]
    public void MakeKey_ChangesOnSourceCustomWbGeometryLensExposureModeProcessingAndX3f()
    {
        var baseSettings = new Adjustments();
        baseSettings.ResolveWhiteBalance((5200, 4));
        var baseKey = MasterRecipePreviewPlanner.MakeKey("photoA.ARW", baseSettings.Capture(), isRaw: true)!;

        // Source switch
        Assert.NotEqual(baseKey, MasterRecipePreviewPlanner.MakeKey("photoB.ARW", baseSettings.Capture(), isRaw: true));

        // Custom temperature
        var customTemp = baseSettings.Clone();
        customTemp.Set(Parameter.Temperature, 7100);
        var tempKey = MasterRecipePreviewPlanner.MakeKey("photoA.ARW", customTemp.Capture(), isRaw: true)!;
        Assert.NotEqual(baseKey, tempKey);
        Assert.Equal(7100.0, tempKey.CustomTemperature);

        // Geometry
        var cropped = baseSettings.Clone();
        cropped.Geometry = new GeometrySettings(CropX: 0.1, CropY: 0.05, CropWidth: 0.8, CropHeight: 0.85, QuarterTurns: 1);
        Assert.NotEqual(baseKey, MasterRecipePreviewPlanner.MakeKey("photoA.ARW", cropped.Capture(), isRaw: true));

        // Lens
        var lensed = baseSettings.Clone();
        lensed.Lens = new LensSettings(Distortion: true, Tca: true, Vignetting: true);
        Assert.NotEqual(baseKey, MasterRecipePreviewPlanner.MakeKey("photoA.ARW", lensed.Capture(), isRaw: true));

        // ExposureMode
        var expMode = baseSettings.Clone();
        expMode.ExposureMode = 2;
        Assert.NotEqual(baseKey, MasterRecipePreviewPlanner.MakeKey("photoA.ARW", expMode.Capture(), isRaw: true));

        // ProcessingIdentity
        var legacyProc = baseSettings.Clone();
        legacyProc.Processing = ProcessingIdentity.C5;
        Assert.NotEqual(baseKey, MasterRecipePreviewPlanner.MakeKey("photoA.ARW", legacyProc.Capture(), isRaw: true));

        // X3fMode
        var x3fLegacy = baseSettings.Clone();
        x3fLegacy.X3fMode = X3fMode.Legacy;
        Assert.NotEqual(baseKey, MasterRecipePreviewPlanner.MakeKey("photoA.ARW", x3fLegacy.Capture(), isRaw: true));
    }

    [Fact]
    public void MakeKey_NormalizesRasterDefaultsAndTracksRasterTemperature()
    {
        var raster = new Adjustments
        {
            ExposureMode = 0,
            X3fMode = X3fMode.Normal,
            Lens = new LensSettings(Distortion: true, Tca: true, Vignetting: true),
            Geometry = new GeometrySettings(CropX: 0.05, CropY: 0.05, CropWidth: 0.9, CropHeight: 0.9),
            Processing = ProcessingIdentity.C5
        };

        var defaultTempKey = MasterRecipePreviewPlanner.MakeKey("photo.JPG", raster.Capture(), isRaw: false)!;
        Assert.Null(defaultTempKey.CustomTemperature);
        Assert.Equal(2, defaultTempKey.ExposureMode);
        Assert.Equal(X3fMode.Legacy, defaultTempKey.X3fMode);
        Assert.Equal(0.0, defaultTempKey.RawNoiseReduction);
        Assert.Equal(new LensSettings(), defaultTempKey.Lens);
        Assert.Equal(raster.Geometry, defaultTempKey.Geometry);
        Assert.Equal(ProcessingIdentity.C5, defaultTempKey.Processing);

        // Changing RAW-only fields on raster does not invalidate raster preview key.
        var rasterRawFieldChanged = raster.Clone();
        rasterRawFieldChanged.ExposureMode = 1;
        rasterRawFieldChanged.X3fMode = X3fMode.Legacy;
        rasterRawFieldChanged.Lens = new LensSettings();
        Assert.Equal(defaultTempKey, MasterRecipePreviewPlanner.MakeKey("photo.JPG", rasterRawFieldChanged.Capture(), isRaw: false));

        // Custom raster temperature updates key.
        var warmed = raster.Clone();
        warmed.SetRasterWhiteBalance(Parameter.Temperature, 5400);
        var warmedKey = MasterRecipePreviewPlanner.MakeKey("photo.JPG", warmed.Capture(), isRaw: false)!;
        Assert.NotEqual(defaultTempKey, warmedKey);
        Assert.Equal(5400.0, warmedKey.CustomTemperature);
    }

    [Fact]
    public void BuildPreviewSettings_StripsHeavyPostStagesAndPreservesBaseline()
    {
        var baseline = new Adjustments
        {
            Processing = ProcessingIdentity.C5,
            X3fMode = X3fMode.Normal,
            ExposureMode = 0,
            HDR = new HDRSettings { Mode = HDRMode.Sdr },
            HDRCameraAIEnabled = true,
            ProRAWDecodeVersion = Adjustments.CurrentProRAWDecodeVersion,
            AIDenoiseEnabled = true,
            Denoise = DenoiseSettings.Clean,
            DisplayChromaDenoise = 2,
            SharpenV2 = new SharpenV2Settings(LuminanceV2: true, Radius: 2.0, Detail: 60, Masking: 30),
            LocalMasks = new LocalMaskStackSettings([new LocalMaskLayer(id: "mask-1", name: "Foreground")]),
            SpotHeal = new SpotHealSettings([new SpotHealItem(id: "spot-1")]),
            PointColor = new PointColorSettings([new PointColorSwatch(SrcHue: 120, HueShift: -15)]),
            SelectiveColor = new SelectiveColorSettings(
                SelectiveColorMethod.Absolute,
                new SelectiveColorBands { Blues = new SelectiveColorBand(Cyan: 25) }),
            Calibration = new CameraCalibrationSettings(ShadowTint: -10, GreenHue: 15),
            BwMixer = new BwMixerSettings(true, new BwMixerWeights(Orange: 25)),
            FilmOptics = new FilmOpticsSettings(HalationAmount: 50, BloomAmount: 35),
            OpticalDiffusionJson = """{"enabled":true,"family":"Shadow-Retaining Mist","preset":"Light 1/4","intensity":0.85}""",
            FilmEmulsionJson = """{"enabled":true,"stock":"Portra 160","format":"120","strength":0.9}""",
            Effects = new PhotoEffectsSettings(VignetteAmount: -30, GrainAmount: 25),
            Geometry = new GeometrySettings(CropX: 0.1, CropY: 0.1, CropWidth: 0.8, CropHeight: 0.8, QuarterTurns: 1),
            Lens = new LensSettings(Distortion: true, Tca: true, Vignetting: true)
        };
        baseline.ResolveWhiteBalance((5300, 6));
        baseline.Set(Parameter.Temperature, 6900);
        baseline.Set(Parameter.Sharpening, 0.75);
        baseline.Set(Parameter.ToneCurve, 0.4);
        var beforeSnapshot = baseline.Capture();

        var recipe = MasterRecipe.All[0];
        var preview = MasterRecipePreviewPlanner.BuildPreviewSettings(baseline, recipe);

        // Input settings must not be mutated.
        Assert.True(baseline.Capture().SameAs(beforeSnapshot));

        // Heavy/unrelated stages stripped.
        Assert.Null(preview.HDR);
        Assert.False(preview.HDRCameraAIEnabled);
        Assert.Null(preview.ProRAWDecodeVersion);
        Assert.False(preview.AIDenoiseEnabled);
        Assert.Equal(new DenoiseSettings(), preview.Denoise);
        Assert.Equal(0, preview.DisplayChromaDenoise);
        Assert.Equal(0.0, preview[Parameter.Sharpening]);
        Assert.True(preview.SharpenV2.IsDefault);
        Assert.True(preview.LocalMasks.IsDefault);
        Assert.True(preview.SpotHeal.IsDefault);
        Assert.True(preview.PointColor.IsDefault);
        Assert.True(preview.BwMixer.IsDefault);
        Assert.Null(preview.OpticalDiffusionJson);
        Assert.Null(preview.FilmEmulsionJson);

        // Baseline decode/geometry/lens/custom WB preserved.
        Assert.False(preview.CameraWhiteBalance);
        Assert.Equal(6900.0, preview[Parameter.Temperature]);
        Assert.Equal(0, preview.ExposureMode);
        Assert.Equal(ProcessingIdentity.C5, preview.Processing);
        Assert.Equal(X3fMode.Normal, preview.X3fMode);
        Assert.Equal(baseline.Geometry, preview.Geometry);
        Assert.Equal(baseline.Lens, preview.Lens);

        // Recipe applied cleanly at full strength.
        Assert.Equal(recipe.Id, preview.MasterRecipeID);
        Assert.Equal(recipe.SettingsVersion, preview.MasterRecipeSettingsVersion);
        Assert.Equal(1.0, preview[Parameter.Strength]);
        Assert.Equal(recipe.ExposureDelta, preview[Parameter.Exposure]);
        Assert.Equal(recipe.TintDelta, preview[Parameter.Tint]);
        Assert.True(preview.Hsl.Equals(recipe.Hsl.Settings()));
        Assert.Equal(recipe.Tone, preview.ToneControls);
        Assert.Equal(recipe.Atmosphere, preview.Atmosphere);
        Assert.Equal(recipe.Grading, preview.ColorGrading);
        Assert.Equal(recipe.Curve, preview.Curve);
        Assert.Equal(recipe.Calibration ?? new CameraCalibrationSettings(), preview.Calibration);
        Assert.Equal(recipe.SelectiveColor ?? new SelectiveColorSettings(), preview.SelectiveColor);
        Assert.Equal(recipe.FilmOptics ?? new FilmOpticsSettings(), preview.FilmOptics);
        var expectedGrain = recipe.Grain ?? new RecipeGrain();
        Assert.Equal(
            new PhotoEffectsSettings(
                GrainAmount: expectedGrain.Amount,
                GrainSize: expectedGrain.Size,
                GrainRoughness: expectedGrain.Roughness,
                GrainToneCurve: expectedGrain.ToneCurve,
                GrainFormatPreset: expectedGrain.FormatPreset),
            preview.Effects);
    }

    [Fact]
    public void Cache_TracksGenerationsAndRejectsStaleOrClearedAccepts()
    {
        var cache = new MasterRecipePreviewCache<string>();
        var keyA = MasterRecipePreviewPlanner.MakeKey("photoA.ARW", new Adjustments(), isRaw: true)!;
        var keyB = MasterRecipePreviewPlanner.MakeKey("photoB.ARW", new Adjustments(), isRaw: true)!;

        var first = cache.Prepare(keyA);
        Assert.NotNull(first);
        Assert.Equal(14, first!.Value.Pending.Count);
        Assert.False(first.Value.ResetPrevious);

        var gen1 = first.Value.Generation;
        Assert.True(cache.Accept("img-0", MasterRecipe.All[0].Id, gen1, keyA));
        Assert.True(cache.Accept("img-1", MasterRecipe.All[1].Id, gen1, keyA));
        Assert.Equal(2, cache.Count);

        // CancelInFlight invalidates gen1 while retaining already-accepted thumbnails.
        cache.CancelInFlight();
        Assert.False(cache.Accept("stale-2", MasterRecipe.All[2].Id, gen1, keyA));
        Assert.Equal(2, cache.Count);

        // Next prepare for same key returns only the 12 uncached recipes.
        var resumed = cache.Prepare(keyA);
        Assert.NotNull(resumed);
        Assert.Equal(12, resumed!.Value.Pending.Count);
        Assert.False(resumed.Value.ResetPrevious);
        foreach (var recipe in resumed.Value.Pending)
            Assert.True(cache.Accept("img-" + recipe.Id, recipe.Id, resumed.Value.Generation, keyA));

        Assert.True(cache.IsComplete(MasterRecipe.All));
        Assert.Null(cache.Prepare(keyA));

        // Switching key clears old images and requests UI reset.
        var switched = cache.Prepare(keyB);
        Assert.NotNull(switched);
        Assert.True(switched!.Value.ResetPrevious);
        Assert.Equal(0, cache.Count);
        Assert.Equal(14, switched.Value.Pending.Count);

        // Stale keyA acceptance is rejected.
        Assert.False(cache.Accept("late-a", MasterRecipe.All[0].Id, resumed.Value.Generation, keyA));

        // Clear wipes everything and bumps generation.
        Assert.True(cache.Clear());
        Assert.Null(cache.Key);
        Assert.Equal(0, cache.Count);
        Assert.False(cache.Accept("late-b", MasterRecipe.All[0].Id, switched.Value.Generation, keyB));
    }

    [Fact]
    public async Task Coordinator_RendersAll14RecipesAsynchronouslyAndReusesCache()
    {
        var renderCalls = 0;
        var delivered = new ConcurrentDictionary<string, string>(StringComparer.Ordinal);
        var resets = 0;
        var callerThreadId = Environment.CurrentManagedThreadId;
        var ranOffCallerThread = false;

        using var coordinator = new MasterRecipePreviewCoordinator<string>(
            renderRecipe: (key, recipe, settings, token) =>
            {
                if (Environment.CurrentManagedThreadId != callerThreadId)
                    ranOffCallerThread = true;
                Interlocked.Increment(ref renderCalls);
                Assert.Equal(recipe.Id, settings.MasterRecipeID);
                return $"{key.SourceId}:{recipe.Id}";
            },
            onPreviewReady: (recipeId, image) => delivered[recipeId] = image,
            onResetPreviews: () => Interlocked.Increment(ref resets),
            dispatchUi: action => action(),
            debounceMs: 0);

        var settings = new Adjustments();
        var key = MasterRecipePreviewPlanner.MakeKey("photoA.ARW", settings, isRaw: true)!;

        // Must not render while Master Recipe panel is hidden.
        coordinator.Sync(key, settings, panelVisible: false, yieldForPriorityWork: false);
        await coordinator.CurrentRunTask;
        Assert.Equal(0, Volatile.Read(ref renderCalls));
        Assert.Equal(0, coordinator.CachedCount);

        // Panel visible -> renders all 14 recipes asynchronously.
        coordinator.Sync(key, settings, panelVisible: true, yieldForPriorityWork: false);
        await coordinator.CurrentRunTask;

        Assert.True(ranOffCallerThread);
        Assert.Equal(14, Volatile.Read(ref renderCalls));
        Assert.Equal(14, coordinator.CachedCount);
        Assert.Equal(14, delivered.Count);
        foreach (var recipe in MasterRecipe.All)
            Assert.Equal($"photoA.ARW:{recipe.Id}", delivered[recipe.Id]);

        // Switching recipes / tweaking non-baseline sliders leaves key unchanged and performs zero extra renders.
        var edited = settings.Clone();
        edited.ApplyMasterRecipe(MasterRecipe.All[3]);
        edited.Set(Parameter.Strength, 0.5);
        edited.Set(Parameter.Exposure, 0.75);
        var sameKey = MasterRecipePreviewPlanner.MakeKey("photoA.ARW", edited, isRaw: true)!;
        Assert.Equal(key, sameKey);

        coordinator.Sync(sameKey, edited, panelVisible: true, yieldForPriorityWork: false);
        await coordinator.CurrentRunTask;
        Assert.Equal(14, Volatile.Read(ref renderCalls));
        Assert.Equal(0, Volatile.Read(ref resets));
    }

    [Fact]
    public async Task Coordinator_DropsStaleResultsOnPhotoSwitchAndClearsImmediately()
    {
        var enteredRecipe2 = new ManualResetEventSlim(false);
        var releaseStaleRecipe2 = new ManualResetEventSlim(false);
        var sawCancellation = false;
        var delivered = new ConcurrentQueue<(string RecipeId, string Image)>();
        var deferredUiQueue = new ConcurrentQueue<Action>();
        var resets = 0;

        using var coordinator = new MasterRecipePreviewCoordinator<string>(
            renderRecipe: (key, recipe, _, token) =>
            {
                if (key.SourceId == "photoA.ARW" && recipe.Id == MasterRecipe.All[1].Id)
                {
                    enteredRecipe2.Set();
                    releaseStaleRecipe2.Wait(TimeSpan.FromSeconds(5));
                    sawCancellation = token.IsCancellationRequested;
                    // Intentionally ignore cancellation and return a stale image to verify generation/key gating.
                    return "STALE-PHOTO-A";
                }
                return $"{key.SourceId}:{recipe.Id}";
            },
            onPreviewReady: (recipeId, image) => delivered.Enqueue((recipeId, image)),
            onResetPreviews: () => Interlocked.Increment(ref resets),
            dispatchUi: action => deferredUiQueue.Enqueue(action),
            debounceMs: 0);

        var settings = new Adjustments();
        var keyA = MasterRecipePreviewPlanner.MakeKey("photoA.ARW", settings, isRaw: true)!;
        var keyB = MasterRecipePreviewPlanner.MakeKey("photoB.ARW", settings, isRaw: true)!;

        coordinator.Sync(keyA, settings, panelVisible: true, yieldForPriorityWork: false);
        var taskA = coordinator.CurrentRunTask;
        Assert.True(enteredRecipe2.Wait(TimeSpan.FromSeconds(5)));

        // Switch photos while Photo A is mid-render: cache clears immediately and cancels Photo A.
        coordinator.Clear();
        Assert.Equal(0, coordinator.CachedCount);
        Assert.Null(coordinator.Key);

        // Drain queued UI callbacks: Photo A's already-queued recipe #1 UI update must be DROPPED because cache was cleared!
        while (deferredUiQueue.TryDequeue(out var uiAction)) uiAction();
        Assert.Empty(delivered);
        Assert.True(Volatile.Read(ref resets) >= 1);

        // Release Photo A worker and let it finish; its late return must be rejected.
        releaseStaleRecipe2.Set();
        await taskA;
        Assert.True(sawCancellation);
        while (deferredUiQueue.TryDequeue(out var uiAction)) uiAction();
        Assert.Empty(delivered);

        // Now render Photo B cleanly.
        coordinator.Sync(keyB, settings, panelVisible: true, yieldForPriorityWork: false);
        await coordinator.CurrentRunTask;
        while (deferredUiQueue.TryDequeue(out var uiAction)) uiAction();

        Assert.Equal(14, coordinator.CachedCount);
        Assert.Equal(14, delivered.Count);
        Assert.All(delivered, item => Assert.StartsWith("photoB.ARW:", item.Image, StringComparison.Ordinal));
    }

    [Fact]
    public async Task Coordinator_YieldsForMainPreviewAndResumesOnlyPendingRecipes()
    {
        var enteredRecipe4 = new ManualResetEventSlim(false);
        var allowRecipe4Continue = new ManualResetEventSlim(false);
        var renderCounts = new ConcurrentDictionary<string, int>(StringComparer.Ordinal);
        var delivered = new ConcurrentDictionary<string, string>(StringComparer.Ordinal);

        using var coordinator = new MasterRecipePreviewCoordinator<string>(
            renderRecipe: (key, recipe, _, token) =>
            {
                if (recipe.Id == MasterRecipe.All[3].Id && !enteredRecipe4.IsSet)
                {
                    enteredRecipe4.Set();
                    allowRecipe4Continue.Wait(TimeSpan.FromSeconds(5));
                    token.ThrowIfCancellationRequested();
                }
                renderCounts.AddOrUpdate(recipe.Id, 1, (_, count) => count + 1);
                return $"{key.SourceId}:{recipe.Id}";
            },
            onPreviewReady: (recipeId, image) => delivered[recipeId] = image,
            onResetPreviews: () => { },
            dispatchUi: action => action(),
            debounceMs: 0);

        var settings = new Adjustments();
        var key = MasterRecipePreviewPlanner.MakeKey("photoA.ARW", settings, isRaw: true)!;

        coordinator.Sync(key, settings, panelVisible: true, yieldForPriorityWork: false);
        var firstRun = coordinator.CurrentRunTask;
        Assert.True(enteredRecipe4.Wait(TimeSpan.FromSeconds(5)));

        // Main-canvas preview starts -> coordinator yields immediately without dropping cached recipes 0..2.
        coordinator.Sync(key, settings, panelVisible: true, yieldForPriorityWork: true);
        allowRecipe4Continue.Set();
        await firstRun;

        Assert.Equal(3, coordinator.CachedCount);
        Assert.Equal(3, delivered.Count);

        // Main-canvas preview settles -> resumes and renders only the 11 remaining recipes.
        coordinator.Sync(key, settings, panelVisible: true, yieldForPriorityWork: false);
        await coordinator.CurrentRunTask;

        Assert.Equal(14, coordinator.CachedCount);
        Assert.Equal(14, delivered.Count);
        foreach (var recipe in MasterRecipe.All)
            Assert.Equal(1, renderCounts[recipe.Id]);
    }

    [Fact]
    public async Task Coordinator_ClearsImmediatelyOnHdrEntryAndMemoryPressure()
    {
        var underPressure = false;
        var resets = 0;
        var renderCalls = 0;

        using var coordinator = new MasterRecipePreviewCoordinator<string>(
            renderRecipe: (key, recipe, _, _) =>
            {
                Interlocked.Increment(ref renderCalls);
                return $"{key.SourceId}:{recipe.Id}";
            },
            onPreviewReady: (_, _) => { },
            onResetPreviews: () => Interlocked.Increment(ref resets),
            dispatchUi: action => action(),
            isUnderMemoryPressure: () => Volatile.Read(ref underPressure),
            debounceMs: 0);

        var sdr = new Adjustments();
        var sdrKey = MasterRecipePreviewPlanner.MakeKey("photoA.ARW", sdr, isRaw: true)!;
        coordinator.Sync(sdrKey, sdr, panelVisible: true, yieldForPriorityWork: false);
        await coordinator.CurrentRunTask;
        Assert.Equal(14, coordinator.CachedCount);

        // Entering HDR mode produces null key -> immediately clears cache and resets tiles.
        var hdr = new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Hdr } };
        var hdrKey = MasterRecipePreviewPlanner.MakeKey("photoA.ARW", hdr, isRaw: true);
        Assert.Null(hdrKey);
        coordinator.Sync(hdrKey, hdr, panelVisible: false, yieldForPriorityWork: false);
        Assert.Equal(0, coordinator.CachedCount);
        Assert.Null(coordinator.Key);
        Assert.Equal(1, Volatile.Read(ref resets));

        // Re-populate in SDR mode, then trigger memory pressure.
        coordinator.Sync(sdrKey, sdr, panelVisible: true, yieldForPriorityWork: false);
        await coordinator.CurrentRunTask;
        Assert.Equal(14, coordinator.CachedCount);

        Volatile.Write(ref underPressure, true);
        var beforeCalls = Volatile.Read(ref renderCalls);
        coordinator.Sync(sdrKey, sdr, panelVisible: true, yieldForPriorityWork: false);
        await coordinator.CurrentRunTask;
        Assert.Equal(0, coordinator.CachedCount);
        Assert.Null(coordinator.Key);
        Assert.Equal(beforeCalls, Volatile.Read(ref renderCalls));
        Assert.Equal(2, Volatile.Read(ref resets));

        // Mid-batch memory pressure aborts rendering and clears partial results.
        Volatile.Write(ref underPressure, false);
        var midBatchResets = 0;
        var midBatchCalls = 0;
        using var midBatchCoordinator = new MasterRecipePreviewCoordinator<string>(
            renderRecipe: (key, recipe, _, _) =>
            {
                var count = Interlocked.Increment(ref midBatchCalls);
                if (count == 2) Volatile.Write(ref underPressure, true);
                return $"{key.SourceId}:{recipe.Id}";
            },
            onPreviewReady: (_, _) => { },
            onResetPreviews: () => Interlocked.Increment(ref midBatchResets),
            dispatchUi: action => action(),
            isUnderMemoryPressure: () => Volatile.Read(ref underPressure),
            debounceMs: 0);

        midBatchCoordinator.Sync(sdrKey, sdr, panelVisible: true, yieldForPriorityWork: false);
        await midBatchCoordinator.CurrentRunTask;
        Assert.Equal(2, Volatile.Read(ref midBatchCalls));
        Assert.Equal(0, midBatchCoordinator.CachedCount);
        Assert.Null(midBatchCoordinator.Key);
        Assert.True(Volatile.Read(ref midBatchResets) >= 1);
    }

    [Fact]
    public async Task Coordinator_DebouncesRapidBaselineChanges()
    {
        var renderedSources = new ConcurrentBag<string>();
        using var coordinator = new MasterRecipePreviewCoordinator<string>(
            renderRecipe: (key, recipe, _, _) =>
            {
                renderedSources.Add(key.SourceId);
                return $"{key.SourceId}:{recipe.Id}";
            },
            onPreviewReady: (_, _) => { },
            onResetPreviews: () => { },
            dispatchUi: action => action(),
            debounceMs: 80);

        var settings = new Adjustments();
        var key1 = MasterRecipePreviewPlanner.MakeKey("photo1.ARW", settings, isRaw: true)!;
        var key2 = MasterRecipePreviewPlanner.MakeKey("photo2.ARW", settings, isRaw: true)!;
        var key3 = MasterRecipePreviewPlanner.MakeKey("photo3.ARW", settings, isRaw: true)!;

        coordinator.Sync(key1, settings, panelVisible: true, yieldForPriorityWork: false);
        coordinator.Sync(key2, settings, panelVisible: true, yieldForPriorityWork: false);
        coordinator.Sync(key3, settings, panelVisible: true, yieldForPriorityWork: false);

        await coordinator.CurrentRunTask;
        Assert.Equal(14, coordinator.CachedCount);
        Assert.Equal(key3, coordinator.Key);
        Assert.All(renderedSources, source => Assert.Equal("photo3.ARW", source));
    }

    [Fact]
    public async Task Coordinator_ImmediateSyncBypassesDebounceOnPanelOpen()
    {
        var completed = 0;
        using var coordinator = new MasterRecipePreviewCoordinator<string>(
            renderRecipe: (key, recipe, _, _) =>
            {
                Interlocked.Increment(ref completed);
                return $"{key.SourceId}:{recipe.Id}";
            },
            onPreviewReady: (_, _) => { },
            onResetPreviews: () => { },
            dispatchUi: action => action(),
            debounceMs: 5_000);

        var settings = new Adjustments();
        var key = MasterRecipePreviewPlanner.MakeKey("photo-open.ARW", settings, isRaw: true)!;
        var sw = System.Diagnostics.Stopwatch.StartNew();
        coordinator.Sync(key, settings, panelVisible: true, yieldForPriorityWork: false, immediate: true);
        await coordinator.CurrentRunTask;
        sw.Stop();

        Assert.Equal(14, Volatile.Read(ref completed));
        Assert.Equal(14, coordinator.CachedCount);
        Assert.True(sw.ElapsedMilliseconds < 2_500, $"Expected immediate panel-open sync to bypass 5000ms debounce, took {sw.ElapsedMilliseconds}ms");
    }

    [Fact]
    public async Task Coordinator_EvictsNativeResourcesOnMemoryPressurePanelCloseAndDispose()
    {
        var underPressure = false;
        var evictions = 0;
        var midBatchEvictions = 0;

        using (var coordinator = new MasterRecipePreviewCoordinator<string>(
            renderRecipe: (key, recipe, _, _) => $"{key.SourceId}:{recipe.Id}",
            onPreviewReady: (_, _) => { },
            onResetPreviews: () => { },
            dispatchUi: action => action(),
            isUnderMemoryPressure: () => Volatile.Read(ref underPressure),
            debounceMs: 0,
            onEvictResources: () => Interlocked.Increment(ref evictions)))
        {
            var settings = new Adjustments();
            var key = MasterRecipePreviewPlanner.MakeKey("photo-evict.ARW", settings, isRaw: true)!;

            coordinator.Sync(key, settings, panelVisible: true, yieldForPriorityWork: false);
            await coordinator.CurrentRunTask;
            Assert.Equal(14, coordinator.CachedCount);
            Assert.Equal(0, Volatile.Read(ref evictions));

            // Collapsing the panel releases pooled native RenderEngine while retaining the 14 small bitmaps.
            coordinator.Sync(key, settings, panelVisible: false, yieldForPriorityWork: false);
            Assert.Equal(14, coordinator.CachedCount);
            Assert.Equal(1, Volatile.Read(ref evictions));

            // System memory pressure during Sync clears cache and synchronously evicts pooled native RenderEngine.
            Volatile.Write(ref underPressure, true);
            coordinator.Sync(key, settings, panelVisible: true, yieldForPriorityWork: false);
            Assert.Equal(0, coordinator.CachedCount);
            Assert.Equal(2, Volatile.Read(ref evictions));
        }

        // Dispose also evicts resources.
        Assert.Equal(3, Volatile.Read(ref evictions));

        // Mid-batch memory pressure inside RunBatchAsync synchronously triggers onEvictResources before session ends.
        Volatile.Write(ref underPressure, false);
        var renderedCount = 0;
        using var midBatchCoordinator = new MasterRecipePreviewCoordinator<string>(
            renderRecipe: (key, recipe, _, _) =>
            {
                if (Interlocked.Increment(ref renderedCount) == 2)
                    Volatile.Write(ref underPressure, true);
                return $"{key.SourceId}:{recipe.Id}";
            },
            onPreviewReady: (_, _) => { },
            onResetPreviews: () => { },
            dispatchUi: action => action(),
            isUnderMemoryPressure: () => Volatile.Read(ref underPressure),
            debounceMs: 0,
            onEvictResources: () => Interlocked.Increment(ref midBatchEvictions));

        var s2 = new Adjustments();
        var k2 = MasterRecipePreviewPlanner.MakeKey("photo-mid.ARW", s2, isRaw: true)!;
        midBatchCoordinator.Sync(k2, s2, panelVisible: true, yieldForPriorityWork: false);
        await midBatchCoordinator.CurrentRunTask;
        Assert.Equal(0, midBatchCoordinator.CachedCount);
        Assert.True(Volatile.Read(ref midBatchEvictions) >= 1);
    }

    [StaFact]
    public void ToolPaletteBuilder_SwitchesLivePreviewAndRestoresDirection1Fallback()
    {
        var builder = new ToolPaletteBuilder();
        var strip = new UniformGrid { Columns = 3 };
        var quietStyle = new Style(typeof(Button));

        builder.BuildMasterRecipes(strip, _ => quietStyle, _ => { });

        // Neutral + 14 Master Recipes = 15 tiles with unchanged AutomationIds and Names.
        Assert.Equal(15, strip.Children.Count);
        Assert.Equal(15, builder.RecipeButtons.Count);
        var neutralButton = builder.RecipeButtons[""];
        Assert.Equal("recipe.neutral", AutomationProperties.GetAutomationId(neutralButton));
        Assert.Equal(Loc.Text("无配方"), AutomationProperties.GetName(neutralButton));
        var neutralArtworkGrid = Assert.IsType<Grid>(Assert.IsType<StackPanel>(neutralButton.Content).Children[0]);
        Assert.Single(neutralArtworkGrid.Children);
        Assert.IsType<EditorIcon>(neutralArtworkGrid.Children[0]);

        var firstRecipe = MasterRecipe.All[0];
        var secondRecipe = MasterRecipe.All[1];
        foreach (var recipe in MasterRecipe.All)
        {
            var button = builder.RecipeButtons[recipe.Id];
            Assert.Equal("recipe." + recipe.Id, AutomationProperties.GetAutomationId(button));
            Assert.Equal(Loc.Text(recipe.Name), AutomationProperties.GetName(button));
            var image = builder.TryGetMasterRecipeImage(recipe.Id);
            Assert.NotNull(image);
            Assert.Equal(Stretch.Uniform, image!.Stretch);
            Assert.True(image.ClipToBounds);
            var fallback = builder.TryGetMasterRecipeFallbackArtwork(recipe.Id);
            if (File.Exists(recipe.ArtworkPath))
            {
                Assert.NotNull(fallback);
                Assert.Same(fallback, image.Source);
                Assert.Equal(Visibility.Visible, image.Visibility);
            }
        }

        // Applying a frozen live preview switches to Stretch.UniformToFill.
        var live1 = CreateSolidBitmap(220, 120, 60, width: 192, height: 128);
        var live2 = CreateSolidBitmap(40, 140, 210, width: 128, height: 192);
        var fallback1 = builder.TryGetMasterRecipeFallbackArtwork(firstRecipe.Id);
        var fallback2 = builder.TryGetMasterRecipeFallbackArtwork(secondRecipe.Id);

        Assert.True(builder.SetMasterRecipePreview(firstRecipe.Id, live1));
        Assert.True(builder.SetMasterRecipePreview(secondRecipe.Id, live2));

        var img1 = builder.TryGetMasterRecipeImage(firstRecipe.Id)!;
        var img2 = builder.TryGetMasterRecipeImage(secondRecipe.Id)!;
        Assert.Same(live1, img1.Source);
        Assert.Equal(Stretch.UniformToFill, img1.Stretch);
        Assert.Equal(Visibility.Visible, img1.Visibility);
        Assert.Same(live2, img2.Source);
        Assert.Equal(Stretch.UniformToFill, img2.Stretch);

        // Passing null restores the Direction 1 static icon with Stretch.Uniform.
        Assert.True(builder.SetMasterRecipePreview(firstRecipe.Id, null));
        Assert.Same(fallback1, img1.Source);
        Assert.Equal(Stretch.Uniform, img1.Stretch);
        Assert.Same(live2, img2.Source);

        // ResetMasterRecipePreviews restores all remaining live previews back to Direction 1 static icons.
        builder.ResetMasterRecipePreviews();
        Assert.Same(fallback1, img1.Source);
        Assert.Equal(Stretch.Uniform, img1.Stretch);
        Assert.Same(fallback2, img2.Source);
        Assert.Equal(Stretch.Uniform, img2.Stretch);

        // Neutral tile remains completely untouched.
        Assert.Equal("recipe.neutral", AutomationProperties.GetAutomationId(neutralButton));
        Assert.Single(neutralArtworkGrid.Children);
        Assert.IsType<EditorIcon>(neutralArtworkGrid.Children[0]);
    }
}
