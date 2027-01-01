using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class LookPreviewPlannerTests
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
        Assert.Equal(192, LookPreviewPlanner.ThumbnailLongEdge);
        Assert.Equal(200, LookPreviewPlanner.RefreshDebounceMs);
        Assert.Equal(6, LookPreviewPlanner.DefaultFilmNeighborPadding);
        Assert.Equal(48, LookPreviewPlanner.DefaultMaxCachedEntries);
        Assert.Equal("", LookPreviewPlanner.NeutralFilmItemId);
        Assert.Equal(4.0 / 3.0, LookTileLayout.PreviewAspectRatio, precision: 6);
        Assert.Equal(3.0, LookTileLayout.PreviewCornerRadius, precision: 6);
        Assert.Equal(46.0, LookTileLayout.FallbackArtworkSize, precision: 6);
    }

    [Fact]
    public void MakeKeys_ReturnNullForEmptySourceOrHdrModeAndAcceptSdrDormantHdr()
    {
        var sdr = new Adjustments();
        Assert.Null(LookPreviewPlanner.MakeMasterRecipeKey(null, sdr.Capture(), isRaw: true));
        Assert.Null(LookPreviewPlanner.MakeMasterRecipeKey("", sdr, isRaw: false));
        Assert.Null(LookPreviewPlanner.MakeFilmKey(null, sdr, isRaw: true));
        Assert.Null(LookPreviewPlanner.MakeFilmKey("", sdr, isRaw: false));

        var hdr = new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Hdr } };
        Assert.Null(LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", hdr.Capture(), isRaw: true));
        Assert.Null(LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", hdr, isRaw: true));
        Assert.Null(LookPreviewPlanner.MakeFilmKey("photo.ARW", hdr, isRaw: true));
        Assert.Null(LookPreviewPlanner.MakeFilmKey("photo.HEIC", hdr, isRaw: false));

        var dormantHdr = new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Sdr } };
        Assert.NotNull(LookPreviewPlanner.MakeMasterRecipeKey("photo.HEIC", dormantHdr, isRaw: false));
        var filmKey = LookPreviewPlanner.MakeFilmKey("photo.HEIC", dormantHdr, isRaw: false);
        Assert.NotNull(filmKey);
        Assert.Null(filmKey!.NormalizedSettings.HDR);
    }

    [Fact]
    public void MakeFilmKey_TracksAllUserEditsStripsMasterRecipeAndRespectsAnalogAvailability()
    {
        var baseline = new Adjustments
        {
            Geometry = new GeometrySettings(CropX: 0.05, CropY: 0.05, CropWidth: 0.9, CropHeight: 0.9, QuarterTurns: 1),
            LocalMasks = new LocalMaskStackSettings([new LocalMaskLayer(id: "m1", name: "Sky")]),
            OpticalDiffusionJson = """{"enabled":true,"family":"Shadow-Retaining Mist","preset":"Light 1/4","intensity":0.5}""",
            FilmEmulsionJson = """{"enabled":true,"stock":"Portra 160","format":"120","strength":0.6}"""
        };
        baseline.ResolveWhiteBalance((5400, 6));
        baseline.Set(Parameter.Exposure, 0.35);
        baseline.Set(Parameter.Strength, 0.6);

        var key1 = LookPreviewPlanner.MakeFilmKey("photo.ARW", baseline, isRaw: true, analogAvailable: true)!;
        var key1Copy = LookPreviewPlanner.MakeFilmKey("photo.ARW", baseline.Clone(), isRaw: true, analogAvailable: true)!;
        Assert.Equal(key1, key1Copy);
        Assert.Equal(key1.GetHashCode(), key1Copy.GetHashCode());

        Assert.Equal(0.6, key1.NormalizedSettings.Values[(int)Parameter.Strength], precision: 6);
        Assert.Equal(0.35, key1.NormalizedSettings.Values[(int)Parameter.Exposure], precision: 6);
        Assert.Equal(baseline.Geometry, key1.NormalizedSettings.Geometry);
        Assert.Single(key1.NormalizedSettings.LocalMasks!.Layers);

        // 改外观强度、曝光、蒙版、照片来源均会改变胶片基线键。
        var strengthChanged = baseline.Clone();
        strengthChanged.Set(Parameter.Strength, 0.85);
        Assert.NotEqual(key1, LookPreviewPlanner.MakeFilmKey("photo.ARW", strengthChanged, isRaw: true));

        var maskChanged = baseline.Clone();
        maskChanged.LocalMasks = new LocalMaskStackSettings();
        Assert.NotEqual(key1, LookPreviewPlanner.MakeFilmKey("photo.ARW", maskChanged, isRaw: true));

        Assert.NotEqual(key1, LookPreviewPlanner.MakeFilmKey("photoB.ARW", baseline, isRaw: true));

        // 不可用 Analog 时移除 Analog 字段。
        var noAnalog = LookPreviewPlanner.MakeFilmKey("photo.ARW", baseline, isRaw: true, analogAvailable: false)!;
        Assert.NotEqual(key1, noAnalog);
        Assert.Null(noAnalog.NormalizedSettings.OpticalDiffusion);
        Assert.Null(noAnalog.NormalizedSettings.FilmEmulsion);

        // 当前有大师配方叠加时，胶片小图参数先清除大师配方再保留用户基础调整。
        var withRecipe = new Adjustments();
        withRecipe.ResolveWhiteBalance((5200, 4));
        withRecipe.Set(Parameter.Exposure, 0.45);
        withRecipe.ApplyMasterRecipe(MasterRecipe.All[0], isRaw: true);
        var filmSettings = LookPreviewPlanner.BuildFilmPreviewSettings(withRecipe, isRaw: true);
        Assert.Null(filmSettings.MasterRecipeID);
        Assert.Null(filmSettings.RecipeOverlay);
        Assert.Equal(0.45, filmSettings[Parameter.Exposure], precision: 6);
    }

    [Fact]
    public void MakeMasterRecipeKey_PreservesBaselineInvarianceAndSensitivity()
    {
        var baseline = new Adjustments();
        baseline.ResolveWhiteBalance((5400, 8));
        var expectedKey = LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", baseline.Capture(), isRaw: true)!;
        Assert.Equal(expectedKey, LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", baseline, isRaw: true));

        var edited = baseline.Clone();
        edited.ApplyMasterRecipe(MasterRecipe.All[0]);
        edited.Set(Parameter.Strength, 0.4);
        edited.Set(Parameter.Contrast, 1.3);
        edited.Set(Parameter.Saturation, 1.2);
        edited.LocalMasks = new LocalMaskStackSettings([new LocalMaskLayer(id: "m1", name: "Sky")]);
        Assert.Equal(expectedKey, LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", edited, isRaw: true));

        var exposureChanged = baseline.Clone();
        exposureChanged.Set(Parameter.Exposure, 0.5);
        Assert.NotEqual(expectedKey, LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", exposureChanged, isRaw: true));

        // 配方键对裁切/方向、镜头、曝光方式、处理版本、X3F 模式均敏感。
        var cropped = baseline.Clone();
        cropped.Geometry = new GeometrySettings(CropX: 0.1, CropY: 0.05, CropWidth: 0.8, CropHeight: 0.85, QuarterTurns: 1);
        Assert.NotEqual(expectedKey, LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", cropped, isRaw: true));

        var lensed = baseline.Clone();
        lensed.Lens = new LensSettings(Distortion: true, Tca: true, Vignetting: true);
        Assert.NotEqual(expectedKey, LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", lensed, isRaw: true));

        var expMode = baseline.Clone();
        expMode.ExposureMode = 2;
        Assert.NotEqual(expectedKey, LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", expMode, isRaw: true));

        var legacyProc = baseline.Clone();
        legacyProc.Processing = ProcessingIdentity.C5;
        Assert.NotEqual(expectedKey, LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", legacyProc, isRaw: true));

        var x3fLegacy = baseline.Clone();
        x3fLegacy.X3fMode = X3fMode.Legacy;
        Assert.NotEqual(expectedKey, LookPreviewPlanner.MakeMasterRecipeKey("photo.ARW", x3fLegacy, isRaw: true));

        // 普通栅格图：归一化 RAW 字段，同时对自定义色温敏感。
        var raster = new Adjustments
        {
            ExposureMode = 0,
            X3fMode = X3fMode.Normal,
            Lens = new LensSettings(Distortion: true, Tca: true, Vignetting: true),
            Processing = ProcessingIdentity.C5
        };
        var rasterKey = LookPreviewPlanner.MakeMasterRecipeKey("photo.JPG", raster, isRaw: false)!;
        Assert.Null(rasterKey.CustomTemperature);
        Assert.Equal(2, rasterKey.ExposureMode);
        Assert.Equal(X3fMode.Legacy, rasterKey.X3fMode);
        Assert.Equal(new LensSettings(), rasterKey.Lens);

        var rasterWarmed = raster.Clone();
        rasterWarmed.SetRasterWhiteBalance(Parameter.Temperature, 5400);
        var warmedKey = LookPreviewPlanner.MakeMasterRecipeKey("photo.JPG", rasterWarmed, isRaw: false)!;
        Assert.NotEqual(rasterKey, warmedKey);
        Assert.Equal(5400.0, warmedKey.CustomTemperature);
    }

    [Fact]
    public void BuildMasterRecipePreviewSettings_StripsHeavyPostStagesWithoutMutatingInput()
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
            BwMixer = new BwMixerSettings(true, new BwMixerWeights(Orange: 25)),
            Geometry = new GeometrySettings(CropX: 0.1, CropY: 0.1, CropWidth: 0.8, CropHeight: 0.8, QuarterTurns: 1),
            Lens = new LensSettings(Distortion: true, Tca: true, Vignetting: true)
        };
        baseline.ResolveWhiteBalance((5300, 6));
        baseline.Set(Parameter.Temperature, 6900);
        baseline.Set(Parameter.Sharpening, 0.75);
        baseline.Set(Parameter.ToneCurve, 0.4);
        var beforeSnapshot = baseline.Capture();

        var recipe = MasterRecipe.All[0];
        var preview = LookPreviewPlanner.BuildMasterRecipePreviewSettings(baseline, recipe, isRaw: true);

        Assert.True(baseline.Capture().SameAs(beforeSnapshot));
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
        Assert.Equal(6900.0, preview[Parameter.Temperature]);
        Assert.Equal(baseline.Geometry, preview.Geometry);
        Assert.Equal(baseline.Lens, preview.Lens);
        Assert.Equal(recipe.Id, preview.MasterRecipeID);
    }

    [Fact]
    public void PrioritizedFilmWindow_OnlyIncludesVisibleAndNeighborsSortedByDistanceThenDownward()
    {
        var ordered = Enumerable.Range(0, 30).Select(i => $"film-{i:D2}").ToArray();
        var visible = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "film-10", "film-11", "film-12" };

        var (vis, nearby) = LookPreviewPlanner.PrioritizedFilmWindow(ordered, visible, neighborPadding: 6);
        Assert.Equal(["film-10", "film-11", "film-12"], vis);
        // 窗口外（<4 或 >18）绝不进入队列；同距离优先下方（13 先于 09）。
        Assert.Equal(
            ["film-13", "film-09", "film-14", "film-08", "film-15", "film-07", "film-16", "film-06", "film-17", "film-05", "film-18", "film-04"],
            nearby);
        Assert.DoesNotContain("film-03", nearby);
        Assert.DoesNotContain("film-19", nearby);

        // 可见集合为空时不排队。
        var empty = LookPreviewPlanner.PrioritizedFilmWindow(ordered, new HashSet<string>(StringComparer.OrdinalIgnoreCase));
        Assert.Empty(empty.Visible);
        Assert.Empty(empty.Nearby);
    }

    [Fact]
    public void Cache_KeepsStaleImagesOnSamePhotoEditClearsOnPhotoSwitchAndEnforcesLruBound()
    {
        var cache = new LookPreviewCache<string>(maxEntries: 4);
        var baseSettings = new Adjustments();
        var editedSettings = baseSettings.Clone();
        editedSettings.Set(Parameter.Exposure, 0.75);

        var filmKeyA1 = LookPreviewPlanner.MakeFilmKey("photoA.ARW", baseSettings, isRaw: true)!;
        var filmKeyA2 = LookPreviewPlanner.MakeFilmKey("photoA.ARW", editedSettings, isRaw: true)!;
        var filmKeyB = LookPreviewPlanner.MakeFilmKey("photoB.ARW", baseSettings, isRaw: true)!;
        var masterKeyA1 = LookPreviewPlanner.MakeMasterRecipeKey("photoA.ARW", baseSettings, isRaw: true)!;
        var masterKeyA2 = LookPreviewPlanner.MakeMasterRecipeKey("photoA.ARW", editedSettings, isRaw: true)!;

        Assert.True(cache.SyncFilmKey(filmKeyA1).Changed);
        Assert.True(cache.SyncMasterRecipeKey(masterKeyA1).Changed);
        Assert.True(cache.AcceptFilm("old-f0", "f0", cache.FilmGeneration, filmKeyA1, null, out _));
        Assert.True(cache.AcceptFilm("old-f1", "f1", cache.FilmGeneration, filmKeyA1, null, out _));
        Assert.True(cache.AcceptMasterRecipe("old-r0", MasterRecipe.All[0].Id, cache.MasterRecipeGeneration, masterKeyA1, null, out _));

        // 同一张照片改参数：旧图保留在缓存中不清空 UI，但所有旧项均进入待重算队列。
        var filmSync = cache.SyncFilmKey(filmKeyA2);
        Assert.True(filmSync.Changed);
        Assert.False(filmSync.ClearedUi);
        Assert.True(cache.TryGetImage(new LookPreviewItemId(LookPreviewDomain.Film, "f0"), out var staleFilm));
        Assert.Equal("old-f0", staleFilm);
        var pendingFilms = cache.PendingIds(
            LookPreviewDomain.Film,
            masterPanelVisible: false,
            filmPanelVisible: true,
            orderedFilmIds: ["f0", "f1"],
            visibleFilmIds: new HashSet<string> { "f0", "f1" });
        Assert.Equal(["f0", "f1"], pendingFilms);

        var masterSync = cache.SyncMasterRecipeKey(masterKeyA2);
        Assert.True(masterSync.Changed);
        Assert.False(masterSync.ClearedUi);
        Assert.True(cache.TryGetImage(new LookPreviewItemId(LookPreviewDomain.MasterRecipe, MasterRecipe.All[0].Id), out var staleRecipe));
        Assert.Equal("old-r0", staleRecipe);

        // 算好新图替换旧图；失败项从缓存移出退回图标。
        Assert.True(cache.AcceptFilm("new-f0", "f0", cache.FilmGeneration, filmKeyA2, null, out _));
        Assert.True(cache.TryGetImage(new LookPreviewItemId(LookPreviewDomain.Film, "f0"), out var freshFilm));
        Assert.Equal("new-f0", freshFilm);
        Assert.True(cache.MarkFilmFailed("f1", cache.FilmGeneration, filmKeyA2));
        Assert.False(cache.HasImage(new LookPreviewItemId(LookPreviewDomain.Film, "f1")));

        // 超出上限 4 时，淘汰最久未用且不在保护集内的条目。
        var protectedSet = new HashSet<LookPreviewItemId>
        {
            new(LookPreviewDomain.Film, "f0"),
            new(LookPreviewDomain.MasterRecipe, MasterRecipe.All[0].Id)
        };
        cache.TouchVisible(protectedSet);
        Assert.True(cache.AcceptFilm("new-f2", "f2", cache.FilmGeneration, filmKeyA2, protectedSet, out _));
        Assert.True(cache.AcceptFilm("new-f3", "f3", cache.FilmGeneration, filmKeyA2, protectedSet, out _));
        Assert.Equal(4, cache.TotalCount);
        Assert.True(cache.AcceptFilm("new-f4", "f4", cache.FilmGeneration, filmKeyA2, protectedSet, out var evicted));
        Assert.Equal(4, cache.TotalCount);
        Assert.NotNull(evicted);
        Assert.Contains(new LookPreviewItemId(LookPreviewDomain.Film, "f2"), evicted!);
        Assert.True(cache.HasImage(new LookPreviewItemId(LookPreviewDomain.Film, "f0")));

        // 换照片：立即清空旧照片缓存，并通知重置界面。
        var switchSync = cache.SyncFilmKey(filmKeyB);
        Assert.True(switchSync.Changed);
        Assert.True(switchSync.ClearedUi);
        Assert.Equal(0, cache.CountFor(LookPreviewDomain.Film));
    }

    [Fact]
    public void Cache_RejectsStaleGenerationAfterCancelInFlightPhotoSwitchAndClear()
    {
        var cache = new LookPreviewCache<string>();
        var s = new Adjustments();
        var masterKeyA = LookPreviewPlanner.MakeMasterRecipeKey("photoA.ARW", s, isRaw: true)!;
        var masterKeyB = LookPreviewPlanner.MakeMasterRecipeKey("photoB.ARW", s, isRaw: true)!;
        var filmKeyA = LookPreviewPlanner.MakeFilmKey("photoA.ARW", s, isRaw: true)!;
        var filmKeyB = LookPreviewPlanner.MakeFilmKey("photoB.ARW", s, isRaw: true)!;

        cache.SyncMasterRecipeKey(masterKeyA);
        cache.SyncFilmKey(filmKeyA);
        var masterGen1 = cache.MasterRecipeGeneration;
        var filmGen1 = cache.FilmGeneration;
        Assert.True(cache.AcceptMasterRecipe("r0", MasterRecipe.All[0].Id, masterGen1, masterKeyA, null, out _));
        Assert.True(cache.AcceptFilm("f0", "f0", filmGen1, filmKeyA, null, out _));

        // 取消在途渲染后，旧代号结果写不进去。
        cache.CancelInFlight();
        Assert.False(cache.AcceptMasterRecipe("stale-r1", MasterRecipe.All[1].Id, masterGen1, masterKeyA, null, out _));
        Assert.False(cache.AcceptFilm("stale-f1", "f1", filmGen1, filmKeyA, null, out _));
        Assert.Equal(2, cache.TotalCount);

        // 换照片后，上一张照片的旧代号写不进去。
        var masterGenBeforeSwitch = cache.MasterRecipeGeneration;
        var filmGenBeforeSwitch = cache.FilmGeneration;
        cache.SyncMasterRecipeKey(masterKeyB);
        cache.SyncFilmKey(filmKeyB);
        Assert.False(cache.AcceptMasterRecipe("late-a", MasterRecipe.All[0].Id, masterGenBeforeSwitch, masterKeyA, null, out _));
        Assert.False(cache.AcceptFilm("late-fa", "f0", filmGenBeforeSwitch, filmKeyA, null, out _));

        // 清空后，清空前代号写不进去。
        var masterGenB = cache.MasterRecipeGeneration;
        var filmGenB = cache.FilmGeneration;
        Assert.True(cache.Clear());
        Assert.Null(cache.MasterRecipeKey);
        Assert.Null(cache.FilmKey);
        Assert.Equal(0, cache.TotalCount);
        Assert.False(cache.AcceptMasterRecipe("after-clear-r", MasterRecipe.All[0].Id, masterGenB, masterKeyB, null, out _));
        Assert.False(cache.AcceptFilm("after-clear-f", "f0", filmGenB, filmKeyB, null, out _));
    }

    [Fact]
    public void InspectorPreferenceStore_PersistsLiveLookPreviewsAndDefaultsTrueOnMissingLegacyOrCorrupt()
    {
        var dir = Path.Combine(Path.GetTempPath(), "rawlab-live-pref-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            var path = Path.Combine(dir, "inspector.json");
            var store = new InspectorPreferenceStore(path);

            // 没存过默认打开。
            Assert.True(store.ReadLiveLookPreviews());

            // 旧文件缺少 liveLookPreviews 字段时默认打开。
            File.WriteAllText(path, """{"expansionMode":"multiByType","photoMargins":true}""");
            Assert.True(store.ReadLiveLookPreviews());
            Assert.Equal(InspectorExpansionMode.MultiByType, store.ReadMode());
            Assert.True(store.ReadPhotoMargins());

            // 关闭后持久化，新建 store 读回仍为关闭，且不丢其他习惯字段。
            store.SaveLiveLookPreviews(false);
            var reloaded = new InspectorPreferenceStore(path);
            Assert.False(reloaded.ReadLiveLookPreviews());
            Assert.Equal(InspectorExpansionMode.MultiByType, reloaded.ReadMode());
            Assert.True(reloaded.ReadPhotoMargins());

            // 重新打开后读回为打开。
            reloaded.SaveLiveLookPreviews(true);
            Assert.True(new InspectorPreferenceStore(path).ReadLiveLookPreviews());

            // 写坏的文件当作打开。
            File.WriteAllText(path, "{corrupt json");
            Assert.True(new InspectorPreferenceStore(path).ReadLiveLookPreviews());
        }
        finally
        {
            try { Directory.Delete(dir, recursive: true); } catch { }
        }
    }

    [StaFact]
    public void ToolPaletteBuilder_UsesUnified4By3FramePreservesHeightContextMenuBadgeAndAutomation()
    {
        var tempDir = Path.Combine(Path.GetTempPath(), "rawlab-look-tile-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempDir);
        try
        {
            var customLut = Path.Combine(tempDir, "MyCustom.cube");
            File.WriteAllText(customLut, "# dummy");
            var compatLut = Path.Combine(tempDir, "Compat.cube");
            File.WriteAllText(compatLut, "# dummy");

            var presetStore = new AdjustmentPresetStore(Path.Combine(tempDir, "presets"));
            var inspector = new InspectorToolController(presetStore, Path.Combine(tempDir, "recent.json"));
            inspector.Films.Add(new FilmEntry("中性", null, null));
            inspector.Films.Add(new FilmEntry("Custom Look", customLut, null));
            inspector.Films.Add(new FilmEntry("Compat Look", compatLut, null, CompatibilityMode: 4));

            var builder = new ToolPaletteBuilder();
            var quietStyle = new Style(typeof(Button));
            var filmStrip = new UniformGrid { Columns = LookTileLayout.Columns, Width = 276 };
            var recipeStrip = new UniformGrid { Columns = LookTileLayout.Columns, Width = 276 };
            var unreadable = new StackPanel();
            var empty = new StackPanel();
            var importBtn = new Button();
            var emptyAction = new Button();
            var searchClear = new Button();

            builder.BuildFilms(
                filmStrip, unreadable, empty, importBtn, emptyAction, searchClear,
                inspector, _ => quietStyle, hasFile: true, exporting: false, transformActive: false,
                () => true, () => true, _ => { }, _ => { }, _ => { }, _ => { });
            builder.BuildMasterRecipes(recipeStrip, _ => quietStyle, _ => { });

            // 模拟宿主面板测量布局：固定 276px 宽（3 列）下的高度。
            filmStrip.Measure(new Size(276, double.PositiveInfinity));
            filmStrip.Arrange(new Rect(0, 0, 276, filmStrip.DesiredSize.Height));
            recipeStrip.Measure(new Size(276, double.PositiveInfinity));
            recipeStrip.Arrange(new Rect(0, 0, 276, recipeStrip.DesiredSize.Height));

            var filmHeightsBefore = builder.FilmButtons.ToDictionary(p => p.Key, p => p.Value.ActualHeight);
            var recipeHeightsBefore = builder.RecipeButtons.ToDictionary(p => p.Key, p => p.Value.ActualHeight);

            // 验证两栏都使用 LookPreviewFrame，且宽高比严格为 4:3、圆角为 3。
            var customBtn = builder.FilmButtons[customLut];
            var customFrame = Assert.IsType<LookPreviewFrame>(Assert.IsType<StackPanel>(customBtn.Content).Children[0]);
            Assert.Equal(LookTileLayout.PreviewAspectRatio, customFrame.ActualWidth / customFrame.ActualHeight, precision: 2);
            Assert.Equal(LookTileLayout.PreviewCornerRadius, customFrame.CornerRadius);
            Assert.NotNull(customBtn.ContextMenu);
            Assert.Equal("Custom Look", AutomationProperties.GetName(customBtn));

            var compatBtn = builder.FilmButtons[compatLut];
            var compatFrame = Assert.IsType<LookPreviewFrame>(Assert.IsType<StackPanel>(compatBtn.Content).Children[0]);
            var compatGrid = Assert.IsType<Grid>(compatFrame.Child);
            Assert.Contains(compatGrid.Children.OfType<Border>(), b => AutomationProperties.GetName(b) == Loc.Text("兼容导入"));

            // 无小图时：大师配方无配方项也是统一 4:3 框 + 居中 Neutral 图标。
            var neutralRecipeBtn = builder.RecipeButtons[""];
            Assert.Equal("recipe.neutral", AutomationProperties.GetAutomationId(neutralRecipeBtn));
            var neutralFrame = Assert.IsType<LookPreviewFrame>(Assert.IsType<StackPanel>(neutralRecipeBtn.Content).Children[0]);
            var neutralGrid = Assert.IsType<Grid>(neutralFrame.Child);
            Assert.Single(neutralGrid.Children);
            Assert.IsType<EditorIcon>(neutralGrid.Children[0]);

            // 填入实时小图后切换为铺满 UniformToFill，且出图前后卡片高度严格不变。
            var live = CreateSolidBitmap(210, 120, 60, 192, 128);
            Assert.True(builder.SetFilmPreview("", live));
            Assert.True(builder.SetFilmPreview(customLut, live));
            Assert.True(builder.SetFilmPreview(compatLut, live));
            Assert.True(builder.SetMasterRecipePreview(MasterRecipe.All[0].Id, live));

            var customImg = builder.TryGetFilmImage(customLut)!;
            Assert.Same(live, customImg.Source);
            Assert.Equal(Stretch.UniformToFill, customImg.Stretch);
            Assert.True(double.IsNaN(customImg.Width));

            filmStrip.Measure(new Size(276, double.PositiveInfinity));
            filmStrip.Arrange(new Rect(0, 0, 276, filmStrip.DesiredSize.Height));
            recipeStrip.Measure(new Size(276, double.PositiveInfinity));
            recipeStrip.Arrange(new Rect(0, 0, 276, recipeStrip.DesiredSize.Height));

            foreach (var (id, heightBefore) in filmHeightsBefore)
                Assert.Equal(heightBefore, builder.FilmButtons[id].ActualHeight, precision: 3);
            foreach (var (id, heightBefore) in recipeHeightsBefore)
                Assert.Equal(heightBefore, builder.RecipeButtons[id].ActualHeight, precision: 3);

            // 退回占位后恢复 46x46 Uniform，卡片高度依然不变。
            builder.ResetFilmPreviews();
            builder.ResetMasterRecipePreviews();
            Assert.Equal(LookTileLayout.FallbackArtworkSize, customImg.Width, precision: 3);
            Assert.Equal(Stretch.Uniform, customImg.Stretch);
            Assert.Equal(Visibility.Collapsed, customImg.Visibility);

            var firstRecipeImg = builder.TryGetMasterRecipeImage(MasterRecipe.All[0].Id)!;
            Assert.Equal(LookTileLayout.FallbackArtworkSize, firstRecipeImg.Width, precision: 3);
            Assert.Equal(Stretch.Uniform, firstRecipeImg.Stretch);
        }
        finally
        {
            try { Directory.Delete(tempDir, recursive: true); } catch { }
        }
    }
}
