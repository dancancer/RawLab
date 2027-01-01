using System.Text.Json;
using System.Text.Json.Nodes;
using RawLab.Windows.Agent;
using Xunit;
using F = RawLab.Windows.AdjustmentField;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
[Trait("Suite", "editing")]
public sealed class MasterRecipeV6Tests
{
    private static MasterRecipe FirstActiveWithDeltas =>
        MasterRecipe.All.First(r => r.ExposureDelta != 0 && r.TintDelta != 0);

    private static MasterRecipe ActiveWithAnalog =>
        MasterRecipe.All.First(r => r.OpticalDiffusion != null || r.FilmEmulsion != null);

    private static MasterRecipe ActiveWithBothAnalog =>
        MasterRecipe.All.First(r => r.OpticalDiffusion != null && r.FilmEmulsion != null);

    private static MasterRecipe LegacyV5(MasterRecipe r) =>
        r with { SettingsVersion = 5, OpticalDiffusion = null, FilmEmulsion = null };

    private static OriginalIdentity RawIdentity(string name = "sample.ARW") =>
        new(name, 1024, 2000, 1000);

    private static OriginalIdentity RasterIdentity(string name = "sample.JPG") =>
        new(name, 1024, 2000, 1000);

    [Fact]
    public void Item1And2_ApplySwitchStrengthAndClearPreserveBaseValuesWithoutAccumulating()
    {
        var first = FirstActiveWithDeltas;
        var second = MasterRecipe.All.First(r => r.Id != first.Id && (r.ExposureDelta != 0 || r.TintDelta != 0));

        var adj = new Adjustments();
        adj.ResolveWhiteBalance((5200, 7));
        adj.Set(Parameter.Exposure, 0.45);
        adj.Set(Parameter.Highlights, -0.25);
        adj.Set(Parameter.Shadows, 0.35);
        adj.Set(Parameter.Temperature, 5900);
        adj.Set(Parameter.Tint, 14);

        adj.ApplyMasterRecipe(first, isRaw: true);
        Assert.Equal(first.Id, adj.MasterRecipeID);
        Assert.Equal(6, adj.MasterRecipeSettingsVersion);
        Assert.True(adj.IsOverlayRecipeActive);
        Assert.False(adj.IsLegacyMasterRecipeActive);
        Assert.Equal(RecipeOverlay.FromRecipe(first), adj.RecipeOverlay);
        Assert.Equal(0.45, adj[Parameter.Exposure], 6);
        Assert.Equal(-0.25, adj[Parameter.Highlights], 6);
        Assert.Equal(0.35, adj[Parameter.Shadows], 6);
        Assert.Equal(5900, adj[Parameter.Temperature], 6);
        Assert.Equal(14, adj[Parameter.Tint], 6);
        Assert.False(adj.CameraWhiteBalance);

        // Consecutive recipe switches replace overlay and style without accumulating base values.
        adj.ApplyMasterRecipe(second, isRaw: true);
        Assert.Equal(second.Id, adj.MasterRecipeID);
        Assert.Equal(RecipeOverlay.FromRecipe(second), adj.RecipeOverlay);
        Assert.Equal(0.45, adj[Parameter.Exposure], 6);
        Assert.Equal(-0.25, adj[Parameter.Highlights], 6);
        Assert.Equal(0.35, adj[Parameter.Shadows], 6);
        Assert.Equal(5900, adj[Parameter.Temperature], 6);
        Assert.Equal(14, adj[Parameter.Tint], 6);

        // Strength drag to 0% keeps base values unscaled in CanonicalEditRecipe and TLV snapshot.
        adj.Set(Parameter.Strength, 0.0);
        adj.Set(Parameter.Exposure, 0.80);
        var stateJson = JsonNode.Parse(CanonicalEditRecipe.EncodeState(adj, isRaster: false))!.AsObject();
        var edits = stateJson["edits"]!.AsObject();
        Assert.Equal(0.80, edits["exposure"]!["ev"]!.GetValue<double>(), 6);
        Assert.Equal(-0.25, edits["tone"]!["highlights"]!.GetValue<double>(), 6);
        Assert.Equal(0.35, edits["tone"]!["shadows"]!.GetValue<double>(), 6);
        Assert.Equal("temperature", edits["white_balance"]!["mode"]!.GetValue<string>());
        Assert.Equal(5900.0, edits["white_balance"]!["temperature_kelvin"]!.GetValue<double>(), 6);
        Assert.Equal(14.0, edits["white_balance"]!["tint"]!.GetValue<double>(), 6);
        var mr = edits["master_recipe"]!.AsObject();
        var secondOverlay = RecipeOverlay.FromRecipe(second);
        Assert.True(mr["stacks_base"]!.GetValue<bool>());
        Assert.Equal(0.0, mr["strength"]!.GetValue<double>(), 6);
        Assert.Equal(secondOverlay.Exposure, mr["exposure_delta_ev"]!.GetValue<double>(), 6);
        Assert.Equal(secondOverlay.Highlights, mr["highlights_delta"]!.GetValue<double>(), 6);
        Assert.Equal(secondOverlay.Shadows, mr["shadows_delta"]!.GetValue<double>(), 6);
        Assert.Equal(secondOverlay.Tint, mr["tint_delta"]!.GetValue<double>(), 6);

        var tlvSnap = ParamsBinaryTlv.SdrSnapshot.FromSdr(adj, isRaster: false, includeDenoise: true, OutputSharpening.Off, null);
        Assert.True(tlvSnap.MasterRecipeStacksBase);
        Assert.Equal(0.80f, tlvSnap.ExposureEv, 5);
        Assert.Equal(-0.25f, tlvSnap.Highlights, 5);
        Assert.Equal(0.35f, tlvSnap.Shadows, 5);
        Assert.Equal((float)secondOverlay.Exposure, tlvSnap.MasterRecipeExposureDeltaEv, 5);
        Assert.Equal((float)secondOverlay.Tint, tlvSnap.MasterRecipeTintDelta, 5);
    }

    [Fact]
    public void Item3_CancelRecipeAndSingleSliderResetVsFullReset()
    {
        var recipe = ActiveWithAnalog;
        var adj = new Adjustments();
        adj.ResolveWhiteBalance((5100, 5));
        adj.Set(Parameter.Exposure, 0.55);
        adj.Set(Parameter.Highlights, -0.30);
        adj.Set(Parameter.Shadows, 0.20);
        adj.Set(Parameter.Temperature, 5700);
        adj.Set(Parameter.Tint, 9);
        adj.ApplyMasterRecipe(recipe, isRaw: true);

        // Single base slider reset keeps recipe and overlay intact.
        var savedWithRecipe = new SavedEdit(RawIdentity(), adj.Capture(), null);
        var singleReset = EditorAdjustmentRules.PrepareReset(
            new EditorResetScope(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Exposure),
            savedWithRecipe,
            analogAvailable: false);
        Assert.Equal(EditorResetStatus.Ready, singleReset.Status);
        var afterSingle = singleReset.Candidate!.Settings.Restore();
        Assert.Equal(0.0, afterSingle[Parameter.Exposure], 6);
        Assert.Equal(recipe.Id, afterSingle.MasterRecipeID);
        Assert.Equal(RecipeOverlay.FromRecipe(recipe), afterSingle.RecipeOverlay);

        // Cancelling v6 recipe clears overlay and style fields while preserving all 5 base values.
        var cleared = adj.Clone();
        cleared.ClearMasterRecipe(isRaw: true);
        Assert.Null(cleared.MasterRecipeID);
        Assert.Null(cleared.RecipeOverlay);
        Assert.Equal(0.55, cleared[Parameter.Exposure], 6);
        Assert.Equal(-0.30, cleared[Parameter.Highlights], 6);
        Assert.Equal(0.20, cleared[Parameter.Shadows], 6);
        Assert.Equal(5700, cleared[Parameter.Temperature], 6);
        Assert.Equal(9, cleared[Parameter.Tint], 6);
        Assert.Equal(1.0, cleared[Parameter.Contrast], 6);
        Assert.Equal(1.0, cleared[Parameter.Saturation], 6);
        Assert.True(cleared.Hsl.IsIdentity);
        Assert.True(cleared.ToneControls.IsIdentity);
        Assert.True(cleared.Atmosphere.IsIdentity);
        Assert.True(cleared.ColorGrading.IsDefault);
        Assert.True(cleared.Curve.IsDefault);
        Assert.Null(cleared.OpticalDiffusionJson);
        Assert.Null(cleared.FilmEmulsionJson);

        // Resetting Looks group via EditorAdjustmentRules clears v6 recipe and keeps base values.
        var looksReset = EditorAdjustmentRules.PrepareReset(
            new EditorResetScope(EditorResetKind.Group, EditorAdjustmentGroup.Looks),
            savedWithRecipe,
            analogAvailable: false);
        Assert.Equal(EditorResetStatus.Ready, looksReset.Status);
        var afterLooks = looksReset.Candidate!.Settings.Restore();
        Assert.Null(afterLooks.MasterRecipeID);
        Assert.Null(afterLooks.RecipeOverlay);
        Assert.Equal(0.55, afterLooks[Parameter.Exposure], 6);
        Assert.Null(afterLooks.OpticalDiffusionJson);
        Assert.Null(afterLooks.FilmEmulsionJson);

        // Full reset clears recipe and all base values.
        var allReset = EditorAdjustmentRules.PrepareReset(
            new EditorResetScope(EditorResetKind.All),
            savedWithRecipe,
            analogAvailable: false);
        Assert.Equal(EditorResetStatus.Ready, allReset.Status);
        var afterAll = allReset.Candidate!.Settings.Restore();
        Assert.Null(afterAll.MasterRecipeID);
        Assert.Null(afterAll.RecipeOverlay);
        Assert.Equal(0.0, afterAll[Parameter.Exposure], 6);
        Assert.Equal(0.0, afterAll[Parameter.Highlights], 6);
        Assert.Equal(0.0, afterAll[Parameter.Shadows], 6);
        Assert.True(afterAll.CameraWhiteBalance);
    }

    [Fact]
    public void Item4_ApplyFromOriginalGatingAndExecution()
    {
        var recipe = FirstActiveWithDeltas;
        var raw = new Adjustments();
        raw.ResolveWhiteBalance((5200, 6));
        Assert.False(raw.CanApplyMasterRecipeFromOriginal(isRaw: true));

        // With active v6 recipe and original base values: disabled.
        raw.ApplyMasterRecipe(recipe, isRaw: true);
        Assert.False(raw.HasNonOriginalBaseAdjustments(isRaw: true));
        Assert.False(raw.CanApplyMasterRecipeFromOriginal(isRaw: true));
        Assert.False(raw.ApplyCurrentMasterRecipeFromOriginal(isRaw: true));

        // Modifying any of the 5 base values enables it.
        raw.Set(Parameter.Exposure, 0.5);
        raw.Set(Parameter.Highlights, -0.2);
        raw.Set(Parameter.Shadows, 0.3);
        raw.Set(Parameter.Temperature, 6000);
        raw.Set(Parameter.Tint, 18);
        raw.Set(Parameter.Strength, 0.65);
        raw.Set(Parameter.Contrast, 1.35);
        Assert.True(raw.HasNonOriginalBaseAdjustments(isRaw: true));
        Assert.True(raw.CanApplyMasterRecipeFromOriginal(isRaw: true));

        Assert.True(raw.ApplyCurrentMasterRecipeFromOriginal(isRaw: true));
        Assert.Equal(0.0, raw[Parameter.Exposure], 6);
        Assert.Equal(0.0, raw[Parameter.Highlights], 6);
        Assert.Equal(0.0, raw[Parameter.Shadows], 6);
        Assert.True(raw.CameraWhiteBalance);
        Assert.Equal(recipe.Id, raw.MasterRecipeID);
        Assert.Equal(6, raw.MasterRecipeSettingsVersion);
        Assert.Equal(RecipeOverlay.FromRecipe(recipe), raw.RecipeOverlay);
        Assert.Equal(0.65, raw[Parameter.Strength], 6);
        Assert.False(raw.CanApplyMasterRecipeFromOriginal(isRaw: true));

        // Raster case: relative WB counts as non-original and resets to (6500, 0).
        var raster = new Adjustments { ExposureMode = 2 };
        raster.ApplyMasterRecipe(recipe, isRaw: false);
        Assert.False(raster.CanApplyMasterRecipeFromOriginal(isRaw: false));
        raster.SetRasterWhiteBalance(Parameter.Temperature, 5400);
        Assert.True(raster.HasNonOriginalBaseAdjustments(isRaw: false));
        Assert.True(raster.CanApplyMasterRecipeFromOriginal(isRaw: false));
        Assert.True(raster.ApplyCurrentMasterRecipeFromOriginal(isRaw: false));
        Assert.Equal(6500.0, raster[Parameter.Temperature], 6);
        Assert.Equal(0.0, raster[Parameter.Tint], 6);
        Assert.False(raster.CanApplyMasterRecipeFromOriginal(isRaw: false));
    }

    [Fact]
    public void Item5_RasterV6UnlocksRelativeWhiteBalanceAndEmitsOverlay()
    {
        var recipe = FirstActiveWithDeltas;
        var raster = new Adjustments { ExposureMode = 2 };
        raster.SetRelativeWhiteBalance(5300, 11);
        raster.ApplyMasterRecipe(recipe, isRaw: false);

        var prepared = PhotoInput.PrepareInputSettings("photo.jpg", raster);
        Assert.Equal(5300.0, prepared[Parameter.Temperature], 6);
        Assert.Equal(11.0, prepared[Parameter.Tint], 6);
        Assert.True(prepared.IsOverlayRecipeActive);

        var stateJson = JsonNode.Parse(CanonicalEditRecipe.EncodeState(prepared, isRaster: true))!.AsObject();
        var edits = stateJson["edits"]!.AsObject();
        Assert.Equal("relative", edits["white_balance"]!["mode"]!.GetValue<string>());
        Assert.Equal(5300.0, edits["white_balance"]!["relative_temperature"]!.GetValue<double>(), 6);
        Assert.Equal(11.0, edits["white_balance"]!["relative_tint"]!.GetValue<double>(), 6);
        var mr = edits["master_recipe"]!.AsObject();
        Assert.True(mr["active"]!.GetValue<bool>());
        Assert.True(mr["stacks_base"]!.GetValue<bool>());
        Assert.Equal(recipe.TintDelta, mr["tint_delta"]!.GetValue<double>(), 6);

        var tlv = ParamsBinaryTlv.SdrSnapshot.FromSdr(prepared, isRaster: true, includeDenoise: true, OutputSharpening.Off, null);
        Assert.True(tlv.MasterRecipeActive);
        Assert.True(tlv.MasterRecipeStacksBase);
        Assert.Equal(4u, tlv.WbMode);
        Assert.Equal(5300f, tlv.WbTempKelvin, 4);
        Assert.Equal(11f, tlv.WbTint, 4);
        Assert.Equal((float)recipe.TintDelta, tlv.MasterRecipeTintDelta, 4);

        var batchSummary = BatchSettingsText.Describe(prepared.Capture(), "look", "photo.jpg");
        Assert.DoesNotContain(Loc.Text("不适用"), batchSummary, StringComparison.Ordinal);
    }

    [Fact]
    public void Item6_LegacyRecordPreservedAndLegacyToV6SwitchResetsLegacyBaseKeepingCustomTemp()
    {
        var legacySpec = LegacyV5(FirstActiveWithDeltas);
        var nextV6 = MasterRecipe.All.First(r => r.Id != legacySpec.Id);

        var legacy = new Adjustments();
        legacy.ResolveWhiteBalance((5000, 10));
        legacy.ApplyMasterRecipe(legacySpec, isRaw: true);
        legacy.Set(Parameter.Temperature, 6200);
        Assert.True(legacy.IsLegacyMasterRecipeActive);
        Assert.Null(legacy.RecipeOverlay);

        // Mismatched RecipeOverlay on snapshot is discarded and treated as legacy.
        var mismatchedSnap = legacy.Capture() with
        {
            MasterRecipeSettingsVersion = 6,
            RecipeOverlay = new RecipeOverlay("other_recipe", 0.5, 0, 0, 5)
        };
        var restoredMismatch = Adjustments.FromSnapshot(mismatchedSnap);
        Assert.Null(restoredMismatch.RecipeOverlay);
        Assert.True(restoredMismatch.IsLegacyMasterRecipeActive);

        // Switching legacy -> v6 resets Exposure/Highlights/Shadows/Tint to 0, keeps custom RAW temp 6200.
        var switched = legacy.Clone();
        switched.ApplyMasterRecipe(nextV6, isRaw: true);
        Assert.True(switched.IsOverlayRecipeActive);
        Assert.Equal(nextV6.Id, switched.MasterRecipeID);
        Assert.Equal(6, switched.MasterRecipeSettingsVersion);
        Assert.Equal(RecipeOverlay.FromRecipe(nextV6), switched.RecipeOverlay);
        Assert.Equal(0.0, switched[Parameter.Exposure], 6);
        Assert.Equal(0.0, switched[Parameter.Highlights], 6);
        Assert.Equal(0.0, switched[Parameter.Shadows], 6);
        Assert.False(switched.CameraWhiteBalance);
        Assert.Equal(6200.0, switched[Parameter.Temperature], 6);
        Assert.Equal(0.0, switched[Parameter.Tint], 6);

        // Switching legacy with camera WB -> v6 keeps CameraWhiteBalance = true and restores AsShot display WB.
        var legacyCam = new Adjustments();
        legacyCam.ResolveWhiteBalance((5100, 8));
        legacyCam.ApplyMasterRecipe(legacySpec, isRaw: true);
        legacyCam.ApplyMasterRecipe(nextV6, isRaw: true);
        Assert.True(legacyCam.CameraWhiteBalance);
        Assert.Equal(5100.0, legacyCam[Parameter.Temperature], 6);
        Assert.Equal(8.0, legacyCam[Parameter.Tint], 6);
    }

    [Fact]
    public void Item7_PreviewPlannerKeyTracksAllFiveBaseFieldsAndBuildPreviewKeepsBase()
    {
        var baseAdj = new Adjustments();
        baseAdj.ResolveWhiteBalance((5200, 4));
        var k0 = LookPreviewPlanner.MakeMasterRecipeKey("a.ARW", baseAdj, isRaw: true)!;

        foreach (var (param, value) in new[]
        {
            (Parameter.Exposure, 0.5),
            (Parameter.Highlights, -0.3),
            (Parameter.Shadows, 0.4),
            (Parameter.Temperature, 6300.0),
            (Parameter.Tint, 15.0)
        })
        {
            var copy = baseAdj.Clone();
            copy.Set(param, value);
            Assert.NotEqual(k0, LookPreviewPlanner.MakeMasterRecipeKey("a.ARW", copy, isRaw: true));
        }

        // Raster tint also invalidates key.
        var raster = new Adjustments { ExposureMode = 2 };
        var kr0 = LookPreviewPlanner.MakeMasterRecipeKey("a.JPG", raster, isRaw: false)!;
        var rasterTint = raster.Clone();
        rasterTint.SetRasterWhiteBalance(Parameter.Tint, 12);
        Assert.NotEqual(kr0, LookPreviewPlanner.MakeMasterRecipeKey("a.JPG", rasterTint, isRaw: false));

        // BuildMasterRecipePreviewSettings preserves all 5 base fields and writes v6 RecipeOverlay.
        var edited = baseAdj.Clone();
        edited.Set(Parameter.Exposure, 0.7);
        edited.Set(Parameter.Highlights, -0.2);
        edited.Set(Parameter.Shadows, 0.25);
        edited.Set(Parameter.Temperature, 6100);
        edited.Set(Parameter.Tint, 12);
        var recipe = ActiveWithAnalog;
        var preview = LookPreviewPlanner.BuildMasterRecipePreviewSettings(edited, recipe, isRaw: true);
        Assert.Equal(0.7, preview[Parameter.Exposure], 6);
        Assert.Equal(-0.2, preview[Parameter.Highlights], 6);
        Assert.Equal(0.25, preview[Parameter.Shadows], 6);
        Assert.Equal(6100, preview[Parameter.Temperature], 6);
        Assert.Equal(12, preview[Parameter.Tint], 6);
        Assert.Equal(RecipeOverlay.FromRecipe(recipe), preview.RecipeOverlay);
        Assert.True(JsonNode.DeepEquals(
            recipe.OpticalDiffusion is { } od ? JsonNode.Parse(od.GetRawText()) : null,
            preview.OpticalDiffusionJson is { } pod ? JsonNode.Parse(pod) : null));
        Assert.True(JsonNode.DeepEquals(
            recipe.FilmEmulsion is { } fe ? JsonNode.Parse(fe.GetRawText()) : null,
            preview.FilmEmulsionJson is { } pfe ? JsonNode.Parse(pfe) : null));
    }

    [Fact]
    public void Item8_TransferSyncPresetAndStoreRoundTripPreserveBaseAndOverlay()
    {
        var recipe = FirstActiveWithDeltas;
        var available = new HashSet<string> { "recipe:" + recipe.Id };
        var rawCtx = new AdjustmentTransferContext("src.ARW", IsRaw: true, AvailableLookIDs: available);
        var rasterCtx = new AdjustmentTransferContext("dst.JPG", IsRaw: false, AvailableLookIDs: available);

        // DependenciesForRecipe(6) omits the 5 base fields.
        var deps6 = AdjustmentFields.DependenciesForRecipe(6);
        Assert.DoesNotContain(F.Exposure, deps6);
        Assert.DoesNotContain(F.Highlights, deps6);
        Assert.DoesNotContain(F.Shadows, deps6);
        Assert.DoesNotContain(F.WhiteBalanceMode, deps6);
        Assert.DoesNotContain(F.Temperature, deps6);
        Assert.DoesNotContain(F.Tint, deps6);

        var src = new Adjustments();
        src.Set(Parameter.Exposure, 1.2);
        src.Set(Parameter.Highlights, -0.4);
        src.Set(Parameter.Shadows, 0.5);
        src.Set(Parameter.Temperature, 6400);
        src.Set(Parameter.Tint, 20);
        src.ApplyMasterRecipe(recipe, isRaw: true);
        src.Set(Parameter.Strength, 0.8);

        var looksOnly = AdjustmentTransfer.Capture(AdjustmentScope.Custom(deps6), new SavedEdit(RawIdentity("src.ARW"), src.Capture(), null), rawCtx);
        var parsedLooks = AdjustmentPayload.Parse(looksOnly.ToJson());
        Assert.NotNull(parsedLooks.Source.Recipe?.RecipeOverlay);
        Assert.Equal(RecipeOverlay.FromRecipe(recipe), parsedLooks.Source.Recipe!.RecipeOverlay);

        // Pasting looks-only onto a RAW target preserves the target's 5 base adjustments.
        var rawTarget = new Adjustments();
        rawTarget.Set(Parameter.Exposure, -0.35);
        rawTarget.Set(Parameter.Highlights, 0.15);
        rawTarget.Set(Parameter.Shadows, -0.10);
        rawTarget.Set(Parameter.Temperature, 4800);
        rawTarget.Set(Parameter.Tint, -9);
        var pastedRaw = AdjustmentTransfer.Prepare(parsedLooks, new SavedEdit(RawIdentity("dst.ARW"), rawTarget.Capture(), null), rawCtx).Settings.Restore();
        Assert.Equal(recipe.Id, pastedRaw.MasterRecipeID);
        Assert.Equal(6, pastedRaw.MasterRecipeSettingsVersion);
        Assert.Equal(0.8, pastedRaw[Parameter.Strength], 6);
        Assert.Equal(RecipeOverlay.FromRecipe(recipe), pastedRaw.RecipeOverlay);
        Assert.Equal(-0.35, pastedRaw[Parameter.Exposure], 6);
        Assert.Equal(0.15, pastedRaw[Parameter.Highlights], 6);
        Assert.Equal(-0.10, pastedRaw[Parameter.Shadows], 6);
        Assert.Equal(4800, pastedRaw[Parameter.Temperature], 6);
        Assert.Equal(-9, pastedRaw[Parameter.Tint], 6);

        // Pasting looks-only onto a raster target preserves target's 5 base values including relative WB.
        var rasterTarget = new Adjustments { ExposureMode = 2 };
        rasterTarget.Set(Parameter.Exposure, 0.25);
        rasterTarget.SetRelativeWhiteBalance(5400, 7);
        var pastedRaster = AdjustmentTransfer.Prepare(parsedLooks, new SavedEdit(RasterIdentity("dst.JPG"), rasterTarget.Capture(), null), rasterCtx).Settings.Restore();
        Assert.Equal(recipe.Id, pastedRaster.MasterRecipeID);
        Assert.Equal(RecipeOverlay.FromRecipe(recipe), pastedRaster.RecipeOverlay);
        Assert.Equal(0.25, pastedRaster[Parameter.Exposure], 6);
        Assert.Equal(5400, pastedRaster[Parameter.Temperature], 6);
        Assert.Equal(7, pastedRaster[Parameter.Tint], 6);

        // Strict validation: v6 recipe_context without recipe_overlay or mismatched id is rejected.
        var badJsonMissing = parsedLooks.ToJson().Replace("\"recipe_overlay\"", "\"_dropped\"", StringComparison.Ordinal);
        Assert.Throws<AdjustmentTransferException>(() => AdjustmentPayload.Parse(badJsonMissing));

        // Task 66 regression: RAW v6 Copy All -> Paste to JPG yields valid none/null WB, re-copyable, and saveable as preset.
        var rawAllSrc = new Adjustments();
        rawAllSrc.ResolveWhiteBalance((5200, 6));
        rawAllSrc.ApplyMasterRecipe(recipe, isRaw: true);
        var rawAllPayload = AdjustmentPayload.Parse(
            AdjustmentTransfer.Capture(AdjustmentScope.All, new SavedEdit(RawIdentity("src-all.ARW"), rawAllSrc.Capture(), null), rawCtx).ToJson());
        var pastedAllRaster = AdjustmentTransfer.Prepare(
            rawAllPayload,
            new SavedEdit(RasterIdentity("dst-all.JPG"), new Adjustments { ExposureMode = 2 }.Capture(), null),
            rasterCtx);
        var recopiedRaster = AdjustmentPayload.Parse(
            AdjustmentTransfer.Capture(AdjustmentScope.All, pastedAllRaster, rasterCtx).ToJson());
        Assert.Equal("none", AdjustmentPayload.Text(recopiedRaster[F.WhiteBalanceMode]));
        Assert.True(AdjustmentPayload.Null(recopiedRaster[F.Tint]));

        // EditStore & PresetStore round-trip preserve PascalCase RecipeOverlay and v6 preset payload.
        var dir = Path.Combine(Path.GetTempPath(), "rawlab-v6-store-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            var photo = Path.Combine(dir, "sample.ARW");
            File.WriteAllBytes(photo, [1, 2, 3, 4]);
            var store = new EditStore(dir);
            store.Save(photo, src.Capture(), null);
            var reloaded = new EditStore(dir).Find(photo)!.Settings.Restore();
            Assert.Equal(RecipeOverlay.FromRecipe(recipe), reloaded.RecipeOverlay);
            Assert.Equal(6, reloaded.MasterRecipeSettingsVersion);
            Assert.Equal(1.2, reloaded[Parameter.Exposure], 6);

            var presetStore = new AdjustmentPresetStore(Path.Combine(dir, "Presets"));
            var savedPreset = presetStore.Create("V6 Raster Preset", recopiedRaster);
            var listedPresets = new AdjustmentPresetStore(Path.Combine(dir, "Presets")).List();
            Assert.Single(listedPresets);
            Assert.Equal(savedPreset.ID, listedPresets[0].ID);
            Assert.Equal(RecipeOverlay.FromRecipe(recipe), listedPresets[0].Payload.Source.Recipe?.RecipeOverlay);
        }
        finally
        {
            try { Directory.Delete(dir, recursive: true); } catch { }
        }
    }

    [Fact]
    public void Item9And10_AgentV6OverlayExposureAndFutureJournalVersion()
    {
        var recipe = FirstActiveWithDeltas;
        var adj = new Adjustments();
        adj.Set(Parameter.Exposure, 0.4);
        adj.Set(Parameter.Highlights, -0.2);
        adj.Set(Parameter.Shadows, 0.3);

        string? filmId = null;
        var leftOut = new List<string>();
        var applied = AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["looks.reference"] = new Dictionary<string, object?> { ["kind"] = "recipe", ["id"] = recipe.Id } },
            adj,
            ref filmId,
            leftOut: leftOut);
        Assert.Contains("looks.reference", applied);
        Assert.Empty(leftOut);
        Assert.Equal(0.4, adj[Parameter.Exposure], 6);
        Assert.Equal(-0.2, adj[Parameter.Highlights], 6);
        Assert.Equal(0.3, adj[Parameter.Shadows], 6);
        Assert.Equal(RecipeOverlay.FromRecipe(recipe), adj.RecipeOverlay);

        var uiSnap = AgentV25ParameterMapper.SnapshotUIState(adj, filmId, isRaw: true);
        var fullState = AgentV25ParameterMapper.SnapshotState(adj, filmId, "sample.ARW", "win-1", isRaw: true);
        var modelSnap = Assert.IsType<Dictionary<string, object?>>(fullState["parameters"]);
        Assert.True(uiSnap.ContainsKey("looks.recipe_overlay"));
        Assert.True(modelSnap.ContainsKey("looks.recipe_overlay"));

        // Agent rejects unknown write to read-only looks.recipe_overlay.
        var roLeftOut = new List<string>();
        var roApplied = AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["looks.recipe_overlay"] = new Dictionary<string, object?> { ["exposure"] = 1.0 } },
            adj,
            ref filmId,
            leftOut: roLeftOut);
        Assert.DoesNotContain("looks.recipe_overlay", roApplied);

        // BatchJournal accepts v6 and rejects v7.
        var v6Job = BatchJob.Create("sample.ARW", adj.Capture(), null, "v6");
        var v6Json = JsonSerializer.Serialize(v6Job);
        var v7Json = v6Json.Replace("\"MasterRecipeSettingsVersion\":6", "\"MasterRecipeSettingsVersion\":7", StringComparison.Ordinal);
        var journalDir = Path.Combine(Path.GetTempPath(), "rawlab-v6-journal-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(journalDir);
        try
        {
            var v6Path = Path.Combine(journalDir, "v6.json");
            var v7Path = Path.Combine(journalDir, "v7.json");
            File.WriteAllText(v6Path, v6Json);
            File.WriteAllText(v7Path, v7Json);
            Assert.False(BatchJournal.IsUnsupportedFutureJournal(v6Path));
            Assert.True(BatchJournal.IsUnsupportedFutureJournal(v7Path));
        }
        finally
        {
            try { Directory.Delete(journalDir, recursive: true); } catch { }
        }
    }

    [Fact]
    public void Item11_V6AnalogFieldsApplyAndScaleOnlyIntensityAndStrength()
    {
        var recipe = ActiveWithBothAnalog;
        var adj = new Adjustments();
        adj.ApplyMasterRecipe(recipe, isRaw: true);
        Assert.NotNull(adj.OpticalDiffusionJson);
        Assert.NotNull(adj.FilmEmulsionJson);

        using var baseOd = JsonDocument.Parse(adj.OpticalDiffusionJson!);
        using var baseFe = JsonDocument.Parse(adj.FilmEmulsionJson!);
        var origIntensity = baseOd.RootElement.GetProperty("intensity").GetDouble();
        var origStrength = baseFe.RootElement.GetProperty("strength").GetDouble();
        var hasExpEv = baseFe.RootElement.TryGetProperty("exposure_ev", out var origExpEvEl);

        // Strength = 0.5 scales intensity and strength by 0.5 without touching other fields.
        adj.Set(Parameter.Strength, 0.5);
        var halfOd = adj.RenderOpticalDiffusion()!.Value;
        var halfFe = adj.RenderFilmEmulsion()!.Value;
        Assert.True(halfOd.GetProperty("enabled").GetBoolean());
        Assert.Equal(Math.Clamp(origIntensity * 0.5, 0.0, 3.0), halfOd.GetProperty("intensity").GetDouble(), 6);
        Assert.True(halfFe.GetProperty("enabled").GetBoolean());
        Assert.Equal(Math.Clamp(origStrength * 0.5, 0.0, 1.0), halfFe.GetProperty("strength").GetDouble(), 6);
        if (hasExpEv)
            Assert.Equal(origExpEvEl.GetDouble(), halfFe.GetProperty("exposure_ev").GetDouble(), 6);

        // Strength = 2.0 clamps intensity to [0, 3] and strength to [0, 1].
        adj.Set(Parameter.Strength, 2.0);
        var doubleOd = adj.RenderOpticalDiffusion()!.Value;
        var doubleFe = adj.RenderFilmEmulsion()!.Value;
        Assert.Equal(Math.Clamp(origIntensity * 2.0, 0.0, 3.0), doubleOd.GetProperty("intensity").GetDouble(), 6);
        Assert.Equal(Math.Clamp(origStrength * 2.0, 0.0, 1.0), doubleFe.GetProperty("strength").GetDouble(), 6);

        // Strength = 0 disables both opticalDiffusion and filmEmulsion (omitted on render; ScaleAnalogObject sets enabled=false, 0).
        adj.Set(Parameter.Strength, 0.0);
        Assert.Null(adj.RenderOpticalDiffusion());
        Assert.Null(adj.RenderFilmEmulsion());
        var zeroOd = Adjustments.ScaleAnalogObject(baseOd.RootElement, isFilmEmulsion: false, strength: 0.0)!.Value;
        var zeroFe = Adjustments.ScaleAnalogObject(baseFe.RootElement, isFilmEmulsion: true, strength: 0.0)!.Value;
        Assert.False(zeroOd.GetProperty("enabled").GetBoolean());
        Assert.Equal(0.0, zeroOd.GetProperty("intensity").GetDouble(), 6);
        Assert.False(zeroFe.GetProperty("enabled").GetBoolean());
        Assert.Equal(0.0, zeroFe.GetProperty("strength").GetDouble(), 6);
    }

    [Fact]
    public void Task65_RetiredCinestill800TExcludedFromSelectionButLegacyRecordsWork()
    {
        Assert.Equal(13, MasterRecipe.All.Count);
        Assert.Equal(14, MasterRecipe.AllIncludingRetired.Count);
        Assert.DoesNotContain(MasterRecipe.All, r => r.Id == "cinestill_800t");
        Assert.Null(MasterRecipe.FindSelectable("cinestill_800t"));

        var retired = MasterRecipe.Find("cinestill_800t");
        Assert.NotNull(retired);
        Assert.True(retired!.Retired);

        // Newly applying retired recipe is rejected by Adjustments.ApplyMasterRecipe.
        var fresh = new Adjustments();
        Assert.Throws<InvalidOperationException>(() => fresh.ApplyMasterRecipe(retired, isRaw: true));
        Assert.Null(fresh.MasterRecipeID);

        // Agent rejects newly applying retired recipe (left out).
        string? retiredFilmId = null;
        var leftOut = new List<string>();
        var applied = AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["looks.reference"] = new Dictionary<string, object?> { ["kind"] = "recipe", ["id"] = "cinestill_800t" } },
            fresh,
            ref retiredFilmId,
            leftOut: leftOut);
        Assert.DoesNotContain("looks.reference", applied);
        Assert.Contains("looks.reference", leftOut);
        Assert.Null(fresh.MasterRecipeID);

        // Existing legacy record referencing cinestill_800t still loads, renders, copies, resets, and exports.
        var legacySnap = new Adjustments().Capture() with
        {
            MasterRecipeID = "cinestill_800t",
            MasterRecipeSettingsVersion = 5
        };
        var restored = Adjustments.FromSnapshot(legacySnap);
        Assert.Equal("cinestill_800t", restored.MasterRecipeID);
        Assert.NotNull(restored.Recipe);
        Assert.True(restored.Recipe!.Retired);
        Assert.False(restored.CanApplyMasterRecipeFromOriginal(isRaw: true));
        Assert.False(restored.ApplyCurrentMasterRecipeFromOriginal(isRaw: true));

        // Agent keeps already-applied retired recipe intact on other edits.
        string? keepFilmId = null;
        var keepLeftOut = new List<string>();
        var keepApplied = AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["light.exposure"] = 0.25 },
            restored,
            ref keepFilmId,
            leftOut: keepLeftOut);
        Assert.Contains("light.exposure", keepApplied);
        Assert.Equal("cinestill_800t", restored.MasterRecipeID);

        // Copy/paste still recognizes retired recipe via AllIncludingRetired.
        var ctx = new AdjustmentTransferContext(
            "legacy.ARW",
            IsRaw: true,
            AvailableLookIDs: MasterRecipe.AllIncludingRetired.Select(r => "recipe:" + r.Id).ToHashSet());
        var copied = AdjustmentTransfer.Capture(AdjustmentScope.All, new SavedEdit(RawIdentity("legacy.ARW"), restored.Capture(), null), ctx);
        var pasted = AdjustmentTransfer.Prepare(copied, new SavedEdit(RawIdentity("dst.ARW"), new Adjustments().Capture(), null), ctx);
        Assert.Equal("cinestill_800t", pasted.Settings.MasterRecipeID);
    }

    [Fact]
    public void Task72_RasterRelativeWhiteBalanceCrossPlatformInterop()
    {
        var fixturePath = Path.Combine(TestInputs.Repo(), "lutools", "tests", "store", "raster-relative-wb-v6-interop.json");
        using var doc = JsonDocument.Parse(File.ReadAllText(fixturePath));
        var expected = doc.RootElement.GetProperty("expected");
        var expTemp = expected.GetProperty("temperature").GetDouble();
        var expTint = expected.GetProperty("tint").GetDouble();
        var winRec = doc.RootElement.GetProperty("windows_record");

        // 1. Unified Windows-format record (CameraWhiteBalance=true + Values[2..3]) preserves relative WB through EditStore + PrepareInputSettings
        var dir = Path.Combine(Path.GetTempPath(), "rawlab-win-raster-wb-interop-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            var photo = Path.Combine(dir, "sample.jpg");
            File.WriteAllBytes(photo, [1, 2, 3, 4]);
            var identity = OriginalIdentity.Read(photo);
            var recObj = JsonNode.Parse(winRec.GetRawText())!.AsObject();
            recObj["Identity"] = JsonSerializer.SerializeToNode(identity);
            var registry = new JsonObject
            {
                ["Version"] = 1,
                ["Records"] = new JsonObject { [identity.Path] = recObj }
            };
            File.WriteAllText(Path.Combine(dir, "edits.json"), registry.ToJsonString());

            var loaded = new EditStore(dir).Find(photo);
            Assert.NotNull(loaded);
            var restored = loaded!.Settings.Restore();
            Assert.True(restored.CameraWhiteBalance);
            Assert.True(restored.IsOverlayRecipeActive);
            var prepared = PhotoInput.PrepareInputSettings(photo, restored);
            Assert.Equal(expTemp, prepared[Parameter.Temperature], 6);
            Assert.Equal(expTint, prepared[Parameter.Tint], 6);

            var wire = JsonNode.Parse(CanonicalEditRecipe.EncodeState(prepared, isRaster: true))!.AsObject();
            var wb = wire["edits"]!["white_balance"]!.AsObject();
            Assert.Equal("relative", wb["mode"]!.GetValue<string>());
            Assert.Equal(expTemp, wb["relative_temperature"]!.GetValue<double>(), 6);
            Assert.Equal(expTint, wb["relative_tint"]!.GetValue<double>(), 6);

            // 2. Plain JPG without recipe keeps identical relative WB round-trip behavior
            var plainPhoto = Path.Combine(dir, "plain.jpg");
            File.WriteAllBytes(plainPhoto, [1, 2, 3, 4]);
            var plain = new Adjustments { ExposureMode = 2 };
            plain.SetRelativeWhiteBalance(expTemp, expTint);
            new EditStore(dir).Save(plainPhoto, plain.Capture(), null);
            var plainReloaded = PhotoInput.PrepareInputSettings(plainPhoto, new EditStore(dir).Find(plainPhoto)!.Settings.Restore());
            Assert.True(plainReloaded.CameraWhiteBalance);
            Assert.Equal(expTemp, plainReloaded[Parameter.Temperature], 6);
            Assert.Equal(expTint, plainReloaded[Parameter.Tint], 6);
        }
        finally
        {
            try { Directory.Delete(dir, recursive: true); } catch { }
        }
    }

    [Fact]
    public void Task72_AgentClearV6RecipeOrSwitchToLutClearsStyleAndPreservesBaseAndCoRequestedParams()
    {
        var recipe = ActiveWithBothAnalog;

        Adjustments MakeV6Base(bool isRaw)
        {
            var s = new Adjustments { ExposureMode = isRaw ? 3 : 2 };
            if (isRaw) s.ResolveWhiteBalance((5200, 6));
            s.Set(Parameter.Exposure, 0.55);
            s.Set(Parameter.Highlights, -0.25);
            s.Set(Parameter.Shadows, 0.30);
            if (isRaw)
            {
                s.Set(Parameter.Temperature, 5900);
                s.Set(Parameter.Tint, -11);
            }
            else
            {
                s.SetRelativeWhiteBalance(4400, 24);
            }
            s.SetEffect(PhotoEffectParameter.VignetteAmount, -18);
            s.ApplyMasterRecipe(recipe, isRaw: isRaw);
            Assert.True(s.IsOverlayRecipeActive);
            Assert.NotNull(s.OpticalDiffusionJson);
            Assert.NotNull(s.FilmEmulsionJson);
            return s;
        }

        static void AssertStyleClearedAndBaseKept(Adjustments s, bool isRaw)
        {
            Assert.Null(s.MasterRecipeID);
            Assert.Null(s.RecipeOverlay);
            Assert.Equal(0.55, s[Parameter.Exposure], 6);
            Assert.Equal(-0.25, s[Parameter.Highlights], 6);
            Assert.Equal(0.30, s[Parameter.Shadows], 6);
            Assert.Equal(isRaw ? 5900.0 : 4400.0, s[Parameter.Temperature], 6);
            Assert.Equal(isRaw ? -11.0 : 24.0, s[Parameter.Tint], 6);
            Assert.Equal(isRaw ? false : true, s.CameraWhiteBalance);
            Assert.Equal(-18.0, s.Effects[PhotoEffectParameter.VignetteAmount], 6);
            Assert.Equal(1.0, s[Parameter.Contrast], 6);
            Assert.Equal(1.0, s[Parameter.Saturation], 6);
            Assert.Equal(0.0, s[Parameter.ToneCurve], 6);
            Assert.True(s.Hsl.IsIdentity);
            Assert.True(s.ToneControls.IsIdentity);
            Assert.True(s.Atmosphere.IsIdentity);
            Assert.True(s.ColorGrading.IsDefault);
            Assert.True(s.Curve.IsDefault);
            Assert.True(s.Calibration.IsDefault);
            Assert.True(s.SelectiveColor.IsDefault);
            Assert.True(s.FilmOptics.IsDefault);
            Assert.Equal(0.0, s.Effects[PhotoEffectParameter.GrainAmount], 6);
            Assert.Null(s.OpticalDiffusionJson);
            Assert.Null(s.FilmEmulsionJson);
        }

        // 1. Null and neutral references clear v6 style and preserve 5 base values on both RAW and JPG
        foreach (var isRaw in new[] { true, false })
        foreach (var clearRef in new object?[] { null, new Dictionary<string, object?> { ["kind"] = "neutral" } })
        {
            var s = MakeV6Base(isRaw);
            string? filmId = null;
            var applied = AgentV25ParameterMapper.ApplyChanges(
                new Dictionary<string, object?> { ["looks.reference"] = clearRef },
                s, ref filmId, mode: "diff", units: "ui", isRaster: !isRaw);
            Assert.Contains("looks.reference", applied);
            Assert.Null(filmId);
            AssertStyleClearedAndBaseKept(s, isRaw);
        }

        // 2. Switching v6 recipe to a film LUT via films list, existing file path, and fallback id clears style
        var tempLutDir = Path.Combine(Path.GetTempPath(), "rawlab-win-lut-switch-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempLutDir);
        try
        {
            var lutFile = Path.Combine(tempLutDir, "Provia.cube");
            File.WriteAllText(lutFile, "LUT_3D_SIZE 2\n");
            var films = new List<FilmEntry> { new("Provia", lutFile, null) };

            var sMatched = MakeV6Base(isRaw: true);
            string? filmMatched = null;
            AgentV25ParameterMapper.ApplyChanges(
                new Dictionary<string, object?> { ["looks.reference"] = new Dictionary<string, object?> { ["kind"] = "lut", ["id"] = "Provia" } },
                sMatched, ref filmMatched, films: films, mode: "diff", units: "ui", isRaster: false);
            Assert.Equal(lutFile, filmMatched);
            AssertStyleClearedAndBaseKept(sMatched, isRaw: true);

            var lutFile2 = Path.Combine(tempLutDir, "Velvia.cube");
            File.WriteAllText(lutFile2, "LUT_3D_SIZE 2\n");
            var sPath = MakeV6Base(isRaw: false);
            string? filmPath = null;
            AgentV25ParameterMapper.ApplyChanges(
                new Dictionary<string, object?> { ["looks.reference"] = lutFile2 },
                sPath, ref filmPath, films: films, mode: "diff", units: "ui", isRaster: true);
            Assert.Equal(Path.GetFullPath(lutFile2), filmPath);
            AssertStyleClearedAndBaseKept(sPath, isRaw: false);

            var sFallback = MakeV6Base(isRaw: true);
            string? filmFallback = null;
            AgentV25ParameterMapper.ApplyChanges(
                new Dictionary<string, object?> { ["looks.reference"] = "builtin:astia" },
                sFallback, ref filmFallback, films: null, mode: "diff", units: "ui", isRaster: false);
            Assert.Equal("builtin:astia", filmFallback);
            AssertStyleClearedAndBaseKept(sFallback, isRaw: true);
        }
        finally
        {
            try { Directory.Delete(tempLutDir, recursive: true); } catch { }
        }

        // 3. Co-requested edits in the same call must apply AFTER clearing the v6 recipe (never wiped)
        foreach (var editMode in new[] { "absolute", "diff" })
        {
            var s = MakeV6Base(isRaw: true);
            string? filmId = null;
            var changes = new Dictionary<string, object?>
            {
                ["light.contrast"] = 22.0,
                ["looks.strength"] = editMode == "absolute" ? 75.0 : -25.0,
                ["color.hsl.hue.red"] = 14.0,
                ["light.exposure"] = editMode == "absolute" ? 0.85 : 0.30,
                ["looks.reference"] = "builtin:provia",
            };
            var applied = AgentV25ParameterMapper.ApplyChanges(changes, s, ref filmId, mode: editMode, units: "ui", isRaster: false);
            Assert.Contains("looks.reference", applied);
            Assert.Equal("builtin:provia", filmId);
            Assert.Null(s.MasterRecipeID);
            Assert.Null(s.RecipeOverlay);
            Assert.Null(s.OpticalDiffusionJson);
            Assert.Null(s.FilmEmulsionJson);
            Assert.Equal(1.22, s[Parameter.Contrast], 6);
            Assert.Equal(0.75, s[Parameter.Strength], 6);
            Assert.Equal(14.0, s.Hsl.Value(0, 0), 6);
            Assert.Equal(0.85, s[Parameter.Exposure], 6);
        }

        // 4. Legacy v5 record and isNetDiff=true (recipeReferenceOnly) keep existing reference-only clear behavior
        var legacy = new Adjustments();
        legacy.ApplyMasterRecipe(LegacyV5(recipe), isRaw: true);
        var legacyContrast = legacy[Parameter.Contrast];
        string? legacyFilm = null;
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["looks.reference"] = null },
            legacy, ref legacyFilm, mode: "diff", units: "ui", isNetDiff: false, isRaster: false);
        Assert.Null(legacy.MasterRecipeID);
        Assert.Equal(legacyContrast, legacy[Parameter.Contrast], 6);

        var netDiffV6 = MakeV6Base(isRaw: true);
        var netDiffContrast = netDiffV6[Parameter.Contrast];
        var netDiffOd = netDiffV6.OpticalDiffusionJson;
        string? netDiffFilm = null;
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["looks.reference"] = null },
            netDiffV6, ref netDiffFilm, mode: "diff", units: "ui", isNetDiff: true, isRaster: false);
        Assert.Null(netDiffV6.MasterRecipeID);
        Assert.Null(netDiffV6.RecipeOverlay);
        Assert.Equal(netDiffContrast, netDiffV6[Parameter.Contrast], 6);
        Assert.Equal(netDiffOd, netDiffV6.OpticalDiffusionJson);
    }
}
