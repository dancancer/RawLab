using System.Text.Json;
using System.Text.Json.Nodes;
using RawLab.Windows;
using F = RawLab.Windows.AdjustmentField;

internal static class MasterRecipeRefinementChecks
{
    public static void Run()
    {
        var recipe = JsonSerializer.Deserialize<MasterRecipe>(
            File.ReadAllText(Path.Combine(RawLab.Windows.Tests.TestInputs.Repo(), "Shared/fixtures/master-recipe-v4.json")),
            new JsonSerializerOptions { PropertyNameCaseInsensitive = true })!;
        Check(MasterRecipe.All.Count == 14 && MasterRecipe.All.All(r =>
            r.SettingsVersion == 5 && r.LutFileName == null && r.LutPath == null &&
            r.LegacyLutFileName != null && r.LegacyLutPath != null && r.IsLookAvailable() &&
            r.Tone != null && r.Atmosphere != null && r.Grading != null && r.Grading.IsValid &&
            r.Curve != null && r.Calibration != null && r.SelectiveColor != null &&
            r.FilmOptics != null && r.Grain != null),
            "All 14 bundled v5 white-box master recipes deserialize with valid parametric controls and legacy LUTs");
        var state = new Adjustments { ToneControls = new(-20, 30, -25), Atmosphere = new(-40, 20) };
        state.Set(Parameter.ToneCurve, .35); state.Set(Parameter.Temperature, 8000); state.Set(Parameter.Sharpening, .75);
        state.ApplyMasterRecipe(recipe);
        Check(state.ToneControls == new ToneControlsSettings(50, -60, 15) && state.Atmosphere == new AtmosphereSettings(12, -6),
            "Explicit v4 application replaces visible tone and atmosphere");
        Check(state.ColorGrading.Shadows == new ColorGradingWheel(210, 8) && state.Curve.Mode == ToneCurveMode.Custom &&
            state.Curve.Points.Count == 5 && state[Parameter.ToneCurve] == 0, "V4 application replaces grading and curve");
        Check(state[Parameter.Temperature] == 8000 && state[Parameter.Sharpening] == .75, "V4 retains independent adjustments");
        var restored = JsonSerializer.Deserialize<AdjustmentSnapshot>(JsonSerializer.Serialize(state.Capture()))!.Restore();
        Check(restored.Capture().SameAs(state.Capture()), "V4 snapshot survives serialization");
        Check(restored.MasterRecipeSettingsVersion == 4, "Snapshot preserves explicit recipe version");
        foreach (var strength in new[] { 0.0, 0.5, 1, 2 }) {
            state.Set(Parameter.Strength, strength);
            Check(state.RenderToneControls == new ToneControlsSettings(Math.Min(100, 50 * strength), Math.Max(-100, -60 * strength), 15 * strength) &&
                state.RenderAtmosphere == new AtmosphereSettings(12 * strength, -6 * strength), "V4 current tone/atmosphere scale once");
            Check(state.RenderGrading.Shadows == new ColorGradingWheel(210, 8 * strength), "Grading scales saturation, not hue");
            Check(strength != 0 || state.RenderCurve.IsIdentity, "Zero strength bypasses the recipe curve");
            Check(state.ToneControls.BlackPoint == 50 && state.Curve.Points.Count == 5, "Rendering preserves visible controls");
            var removed = state.Clone(); removed.ResolveWhiteBalance((5300, 8));
            var before = removed.Request("photo.ARW", null, 0, null);
            removed.ClearMasterRecipe();
            var after = removed.Request("photo.ARW", null, 0, null);
            Check(removed.MasterRecipeID == null && removed.ToneControls == state.RenderToneControls &&
                removed.Atmosphere == state.RenderAtmosphere && removed.ColorGrading == state.RenderGrading &&
                removed.Curve == state.RenderCurve && before.ExposureEv == after.ExposureEv && before.Tint == after.Tint &&
                before.WbMode == after.WbMode, "Direct recipe removal materializes every owned field once");
        }
        var legacy = JsonSerializer.SerializeToNode(state.Capture())!.AsObject();
        legacy.Remove("MasterRecipeSettingsVersion");
        var old = legacy.Deserialize<AdjustmentSnapshot>()!.Restore();
        Check(old.MasterRecipeSettingsVersion == 3 && old.RenderToneControls == old.ToneControls && old.RenderCurve == old.Curve &&
            old.RenderGrading == old.ColorGrading && old.RenderAtmosphere == old.Atmosphere, "Missing version retains independent modern controls");
        Check(!old.Capture().SameAs(state.Capture()), "Different recipe semantics are a snapshot change");
        legacy["MasterRecipeSettingsVersion"] = 6;
        try { _ = legacy.Deserialize<AdjustmentSnapshot>()!.Restore(); throw new Exception("Future recipe version accepted"); }
        catch (InvalidDataException) { }
        var v4NoV5Scale = state.Clone();
        v4NoV5Scale.Atmosphere = new(12, -6, 16);
        v4NoV5Scale.Calibration = new(ShadowTint: 20, RedHue: -10);
        v4NoV5Scale.SelectiveColor = new(SelectiveColorMethod.Absolute, new SelectiveColorBands { Reds = new(Cyan: 14) });
        v4NoV5Scale.FilmOptics = new(HalationAmount: 24, BloomAmount: 18);
        v4NoV5Scale.Effects = new(GrainAmount: 30);
        v4NoV5Scale.Set(Parameter.Strength, .5);
        Check(v4NoV5Scale.V5RefinementScale == 1 && v4NoV5Scale.RenderAtmosphere == new AtmosphereSettings(6, -3, 16) &&
            v4NoV5Scale.RenderCalibration == v4NoV5Scale.Calibration &&
            v4NoV5Scale.RenderSelectiveColor == v4NoV5Scale.SelectiveColor &&
            v4NoV5Scale.RenderFilmOptics == v4NoV5Scale.FilmOptics &&
            v4NoV5Scale.RenderEffects == v4NoV5Scale.Effects,
            "V4 recipe does not scale texture, calibration, selectiveColor, filmOptics, or grain");
        var flat = new ToneCurveSettings(ToneCurveMode.Custom, [new(0, 0), new(.2, .8), new(.4, .8), new(1, 1)]);
        Check(flat.Scaled(2).Points.Select(p => p.Y).SequenceEqual(new[] { 0.0, 1, 1, 1 }), "Extreme manual curve scaling stays monotone");
        state.ResolveWhiteBalance((5300, 8)); state.Set(Parameter.Strength, .5);
        var detached = EditorAdjustmentRules.PrepareReset(new(EditorResetKind.Group, EditorAdjustmentGroup.Looks),
            new(new("photo.ARW", 1, 2, 3), state.Capture(), null));
        Check(detached.Status == EditorResetStatus.Ready, "V4 look reset is representable");
        Check(detached.MaterializedFields!.Contains("曲线") && detached.MaterializedFields!.Contains("颜色分级"),
            "Recipe removal reports materialized curve and grading controls");
        var independent = detached.Candidate!.Settings.Restore();
        Check(independent.MasterRecipeID == null && independent.ToneControls == state.RenderToneControls &&
            independent.Atmosphere == state.RenderAtmosphere && independent.ColorGrading == state.RenderGrading && independent.Curve == state.RenderCurve,
            "V4 look reset materializes modern controls once");
        var extreme = state.Clone(); extreme.Set(Parameter.Exposure, 4); extreme.Set(Parameter.Strength, 2);
        var unchanged = extreme.Capture();
        try { extreme.ClearMasterRecipe(); throw new Exception("Unrepresentable direct removal accepted"); }
        catch (InvalidDataException) { Check(extreme.Capture().SameAs(unchanged), "Blocked removal preserves the original edit"); }
        Console.WriteLine("PASS: master recipe refinements apply and persist");
        Transfer(recipe);
        RunV5();
    }

    private static void RunV5()
    {
        var v5 = JsonSerializer.Deserialize<MasterRecipe>(
            File.ReadAllText(Path.Combine(RawLab.Windows.Tests.TestInputs.Repo(), "Shared/fixtures/master-recipe-v5.json")),
            new JsonSerializerOptions { PropertyNameCaseInsensitive = true })!;
        v5.Validate();
        try
        {
            (v5 with { LutFileName = "takashi_yasui_zen.cube" }).Validate();
            throw new Exception("Hybrid v5 recipe with non-null LutFileName accepted");
        }
        catch (InvalidDataException) { }
        Check(v5.SettingsVersion == 5 && v5.LutFileName == null && v5.LutPath == null &&
            v5.LutPathForVersion(5) == null && v5.LegacyLutFileName == "takashi_yasui_zen.cube" &&
            v5.LegacyLutPath != null && v5.LutPathForVersion(4) == v5.LegacyLutPath && v5.IsLookAvailable(5),
            "V5 fixture resolves null LUT for v5, legacy LUT for v4, and is available without a LUT file");

        var vignette = new PhotoEffectsSettings(-24, 42, 12, 68, 15, 33, 40, 20, GrainToneCurve.Legacy, GrainFormatPreset.Custom);
        var pointColor = new PointColorSettings([new(120, 0.5, 0.5, HueShift: 12)]);
        var bwMixer = new BwMixerSettings(true, new(Red: 30));
        var sharpenV2 = new SharpenV2Settings(true, 1.5, 40, 15);
        var lens = new LensSettings(Distortion: true, DefringePurpleAmount: 8);
        var geometry = new GeometrySettings(StraightenDegrees: 2.5);
        var denoise = new DenoiseSettings(Enabled: true, Luma: 20, Chroma: 40, Coarse: 35);

        var state = new Adjustments {
            Effects = vignette, PointColor = pointColor, BwMixer = bwMixer,
            SharpenV2 = sharpenV2, Lens = lens, Geometry = geometry, Denoise = denoise
        };
        state.Set(Parameter.Temperature, 7400);
        state.Set(Parameter.Sharpening, 0.6);
        state.ApplyMasterRecipe(v5);

        Check(state.HasLook && !state.RequiresLutFile && state.MasterRecipeSettingsVersion == 5,
            "Active v5 white-box recipe keeps HasLook true and RequiresLutFile false");
        Check(state.ToneControls == new ToneControlsSettings(-6, 4, 8) &&
            state.Atmosphere == new AtmosphereSettings(8, 4, 6) &&
            state.Calibration == new CameraCalibrationSettings(-4, 8, 4, 12, -10, -14, 8) &&
            state.Curve.ApplyToLuminosity && !state.Curve.Channels.Blue.IsDefault &&
            state.ColorGrading.Shadows == new ColorGradingWheel(210, 10, -4) &&
            state.ColorGrading.Blending == 42 && state.ColorGrading.Balance == -12 &&
            state.SelectiveColor.Method == SelectiveColorMethod.Relative &&
            state.SelectiveColor.Bands.Reds == new SelectiveColorBand(-6, 4, 6, 2) &&
            state.SelectiveColor.Bands.Blacks == new SelectiveColorBand(6, 0, -4, 4) &&
            state.FilmOptics == new FilmOpticsSettings(12, 78, 36, -8, 10, 80, 40),
            "V5 application writes all parametric groups cleanly");
        Check(state.Effects.GrainAmount == 10 && state.Effects.GrainSize == 18 && state.Effects.GrainRoughness == 65 &&
            state.Effects.GrainToneCurve == GrainToneCurve.NegativeAsymmetric &&
            state.Effects.GrainFormatPreset == GrainFormatPreset.Film135 &&
            state.Effects.VignetteAmount == -24 && state.Effects.VignetteMidpoint == 42 &&
            state.Effects.VignetteRoundness == 12 && state.Effects.VignetteFeather == 68 &&
            state.Effects.VignetteHighlights == 15,
            "V5 application sets grain fields while preserving vignette untouched");
        Check(state[Parameter.Temperature] == 7400 && state[Parameter.Sharpening] == 0.6 &&
            state.Denoise == denoise && state.Lens == lens && state.Geometry == geometry &&
            state.PointColor == pointColor && state.BwMixer == bwMixer && state.SharpenV2 == sharpenV2,
            "V5 application preserves independent controls");

        var unknownSnapshot = state.Capture() with { MasterRecipeID = "unknown_recipe_id" };
        Check(unknownSnapshot.RequiresLutFile && unknownSnapshot.Restore().RequiresLutFile,
            "Unknown master recipe ID requires LUT lookup and is not treated as available");
        var v4Snapshot = state.Capture() with { MasterRecipeSettingsVersion = 4 };
        Check(v4Snapshot.RequiresLutFile && v4Snapshot.Restore().RequiresLutFile,
            "V4 recipe snapshot requires its legacy LUT file");
        var neutralState = new Adjustments();
        Check(!neutralState.HasLook && !neutralState.RequiresLutFile, "Neutral state has no look and requires no LUT");

        foreach (var strength in new[] { 0.0, 0.5, 1.0, 1.5, 2.0 }) {
            state.Set(Parameter.Strength, strength);
            Check(state.V5RefinementScale == strength, "V5RefinementScale matches recipe strength");
            Check(state.RenderAtmosphere == new AtmosphereSettings(8 * strength, 4 * strength, 6 * strength),
                "V5 scales clarity, dehaze, and texture at strength " + strength);
            Check(state.RenderCalibration == new CameraCalibrationSettings(
                -4 * strength, 8 * strength, 4 * strength, 12 * strength, -10 * strength, -14 * strength, 8 * strength),
                "V5 scales all 7 calibration fields at strength " + strength);
            Check(state.RenderSelectiveColor.Method == SelectiveColorMethod.Relative &&
                state.RenderSelectiveColor.Bands.Reds == new SelectiveColorBand(-6 * strength, 4 * strength, 6 * strength, 2 * strength) &&
                state.RenderSelectiveColor.Bands.Blacks == new SelectiveColorBand(6 * strength, 0, -4 * strength, 4 * strength) &&
                state.RenderSelectiveColor.Bands.Greens.IsDefault,
                "V5 scales selectiveColor bands and preserves method at strength " + strength);
            Check(state.RenderFilmOptics == new FilmOpticsSettings(12 * strength, 78, 36, -8, 10 * strength, 80, 40),
                "V5 scales only halation/bloom amounts while preserving threshold, radius, and hue at strength " + strength);
            Check(state.RenderEffects == (state.Effects with { GrainAmount = 10 * strength }),
                "V5 scales only grain amount while preserving grain config and vignette at strength " + strength);
            Check(state.RenderGrading.Shadows == new ColorGradingWheel(210, 10 * strength, -4 * strength) &&
                state.RenderGrading.Highlights == new ColorGradingWheel(40, 8 * strength, 4 * strength) &&
                state.RenderGrading.Blending == 42 && state.RenderGrading.Balance == -12,
                "V5 scales grading saturation and luminance while preserving hue, blending, and balance");
            Check(state.RenderCurve.ApplyToLuminosity && (strength != 0 || state.RenderCurve.IsIdentity),
                "V5 scales master and RGB channel curves while preserving applyToLuminosity");

            var removed = state.Clone();
            removed.ResolveWhiteBalance((5300, 8));
            removed.ClearMasterRecipe();
            Check(removed.MasterRecipeID == null &&
                removed.Atmosphere == state.RenderAtmosphere &&
                removed.Calibration == state.RenderCalibration &&
                removed.SelectiveColor == state.RenderSelectiveColor &&
                removed.FilmOptics == state.RenderFilmOptics &&
                removed.Effects == state.RenderEffects &&
                removed.ColorGrading == state.RenderGrading &&
                removed.Curve == state.RenderCurve,
                "V5 ClearMasterRecipe materializes every v5 scaled control losslessly at strength " + strength);
        }

        // Clamping bounds at 150%
        var clamped = state.Clone();
        clamped.Atmosphere = new(80, -80, 80);
        clamped.Calibration = new(80, -80, 80, -80, 80, -80, 80);
        clamped.SelectiveColor = new(SelectiveColorMethod.Absolute, new SelectiveColorBands { Reds = new(-80, 80, -80, 80) });
        clamped.FilmOptics = new(HalationAmount: 80, HalationThreshold: 78, HalationRadius: 36, HalationHue: -8, BloomAmount: 70, BloomThreshold: 80, BloomRadius: 40);
        clamped.Effects = clamped.Effects with { GrainAmount = 80 };
        clamped.Set(Parameter.Strength, 1.5);
        Check(clamped.RenderAtmosphere == new AtmosphereSettings(100, -100, 100) &&
            clamped.RenderCalibration == new CameraCalibrationSettings(100, -100, 100, -100, 100, -100, 100) &&
            clamped.RenderSelectiveColor.Bands.Reds == new SelectiveColorBand(-100, 100, -100, 100) &&
            clamped.RenderFilmOptics.HalationAmount == 100 && clamped.RenderFilmOptics.BloomAmount == 100 &&
            clamped.RenderEffects.GrainAmount == 100,
            "V5 render scaling clamps signed fields to [-100,100] and unsigned amounts to [0,100]");

        // EditorAdjustmentRules detach reports v5 materialized fields and passes SameEffective
        state.ResolveWhiteBalance((5300, 8));
        state.Set(Parameter.Strength, 0.5);
        var detached = EditorAdjustmentRules.PrepareReset(new(EditorResetKind.Group, EditorAdjustmentGroup.Looks),
            new(new("photo.ARW", 1, 2, 3), state.Capture(), "recipe:" + v5.Id));
        Check(detached.Status == EditorResetStatus.Ready && detached.Candidate!.Look == null,
            "V5 look reset succeeds via SameEffective");
        var materialized = detached.MaterializedFields ?? Array.Empty<string>();
        Check(materialized.Contains("纹理") &&
            materialized.Contains("相机校准") &&
            materialized.Contains("可选颜色") &&
            materialized.Contains("光晕") &&
            materialized.Contains("柔光") &&
            materialized.Contains("颗粒"),
            "V5 look reset reports all materialized v5 fields");

        // CanonicalEditRecipe and ParamsBinaryTlv emit scaled v5 values and null LUT path
        var encoded = JsonNode.Parse(CanonicalEditRecipe.EncodeState(state, isRaster: false, lutPath: v5.LutPathForVersion(5)))!.AsObject();
        var encodedEdits = encoded["edits"]!.AsObject();
        Check(encoded["schema_version"]!.GetValue<int>() == 20 &&
            encodedEdits["look"]!["path"] == null &&
            Math.Abs(encodedEdits["effects"]!["texture"]!.GetValue<double>() - 0.03) < 1e-9 &&
            Math.Abs(encodedEdits["effects"]!["grain_amount"]!.GetValue<double>() - 5.0) < 1e-9 &&
            Math.Abs(encodedEdits["effects"]!["halation"]!["amount"]!.GetValue<double>() - 6.0) < 1e-9 &&
            Math.Abs(encodedEdits["effects"]!["bloom"]!["amount"]!.GetValue<double>() - 5.0) < 1e-9 &&
            Math.Abs(encodedEdits["color"]!["calibration"]!["shadow_tint"]!.GetValue<double>() - (-2.0)) < 1e-9 &&
            Math.Abs(encodedEdits["color"]!["selective_color"]!["bands"]!["reds"]!["cyan"]!.GetValue<double>() - (-3.0)) < 1e-9,
            "CanonicalEditRecipe.EncodeState emits scaled v5 controls and null LUT path");

        var tlvSnap = ParamsBinaryTlv.SdrSnapshot.FromSdr(state, isRaster: false, lutPath: v5.LutPathForVersion(5));
        Check(tlvSnap.SchemaVersion == 20u && tlvSnap.LookPath == null &&
            Math.Abs(tlvSnap.Texture - 0.03f) < 1e-6f &&
            Math.Abs(tlvSnap.GrainAmount - 5.0f) < 1e-6f &&
            Math.Abs(tlvSnap.HalationAmount - 6.0f) < 1e-6f &&
            Math.Abs(tlvSnap.BloomAmount - 5.0f) < 1e-6f &&
            Math.Abs(tlvSnap.CalShadowTint - (-2.0f)) < 1e-6f &&
            tlvSnap.SelectiveColor == state.RenderSelectiveColor,
            "ParamsBinaryTlv.SdrSnapshot.FromSdr emits scaled v5 controls and null LUT path");

        var probeEncoded = JsonNode.Parse(CanonicalEditRecipe.EncodeStage4ProbeState(state, isRaster: false))!.AsObject();
        Check(Math.Abs(probeEncoded["edits"]!["color"]!["calibration"]!["shadow_tint"]!.GetValue<double>() - (-2.0)) < 1e-9,
            "EncodeStage4ProbeState preserves scaled v5 calibration");

        TransferV5(v5);
        Console.WriteLine("PASS: master recipe v5 white-box controls, scaling, detach, encoding and transfer");
    }

    private static void TransferV5(MasterRecipe v5)
    {
        var context = new AdjustmentTransferContext("source-v5", true, new HashSet<string> { "recipe:" + v5.Id },
            CameraWhiteBalance: (5200, 10));
        var identity = new OriginalIdentity("photo.ARW", 1, 2, 3);
        SavedEdit Edit(Adjustments value, string? look = null) => new(identity, value.Capture(), look);

        var deps5 = AdjustmentFields.DependenciesForRecipe(5);
        Check(deps5.IsSupersetOf(AdjustmentFields.DependenciesForRecipe(4)) &&
            deps5.IsSupersetOf(AdjustmentFields.V5RefinementScalars) &&
            deps5.IsSupersetOf(AdjustmentFields.V5ConfigFields) &&
            deps5.Contains(F.SelectiveColor),
            "DependenciesForRecipe(5) includes all v5 refinement scalars, config fields, and selective_color");

        var source = new Adjustments();
        source.ApplyMasterRecipe(v5);
        source.ResolveWhiteBalance((5200, 10));
        var v5Fields = AdjustmentFields.V5RefinementScalars.Concat(AdjustmentFields.V5ConfigFields).Append(F.SelectiveColor).ToArray();
        foreach (var strength in new[] { 0.0, 0.5, 1.0, 1.5, 2.0 }) {
            source.Set(Parameter.Strength, strength);
            var partial = AdjustmentTransfer.Capture(AdjustmentScope.Custom(v5Fields), Edit(source, "recipe:" + v5.Id), context);
            var plainTarget = new Adjustments { Effects = new PhotoEffectsSettings(VignetteAmount: -18) };
            var plain = AdjustmentTransfer.Prepare(partial, Edit(plainTarget), context).Settings.Restore();
            Check(plain.MasterRecipeID == null &&
                plain.Atmosphere.Texture == source.RenderAtmosphere.Texture &&
                plain.Calibration == source.RenderCalibration &&
                plain.SelectiveColor == source.RenderSelectiveColor &&
                plain.FilmOptics == source.RenderFilmOptics &&
                plain.Effects.GrainAmount == source.RenderEffects.GrainAmount &&
                plain.Effects.GrainSize == 18 && plain.Effects.GrainRoughness == 65 &&
                plain.Effects.GrainToneCurve == GrainToneCurve.NegativeAsymmetric &&
                plain.Effects.GrainFormatPreset == GrainFormatPreset.Film135 &&
                plain.Effects.VignetteAmount == -18,
                "Partial v5 transfer materializes scaled v5 controls once while preserving vignette at strength " + strength);

            var full = AdjustmentTransfer.Capture(AdjustmentScope.All, Edit(source, "recipe:" + v5.Id), context);
            var copiedEdit = AdjustmentTransfer.Prepare(full, Edit(new()), context);
            var copied = copiedEdit.Settings.Restore();
            Check(copiedEdit.Look == "recipe:" + v5.Id && copied.MasterRecipeID == v5.Id &&
                copied.MasterRecipeSettingsVersion == 5 && copied[Parameter.Strength] == strength &&
                copied.Atmosphere == source.Atmosphere && copied.Calibration == source.Calibration &&
                copied.SelectiveColor == source.SelectiveColor && copied.FilmOptics == source.FilmOptics &&
                copied.Effects == source.Effects,
                "Full v5 transfer retains version 5 and logical controls at strength " + strength);
        }

        // Partial v5 look downgrades to neutral (unlike v4 which downgrades to recipe-lut:<id>)
        source.Set(Parameter.Strength, 0.5);
        var incompleteV5 = AdjustmentTransfer.Capture(AdjustmentScope.Custom(AdjustmentFields.DependenciesForRecipe(4)),
            Edit(source, "recipe:" + v5.Id), context);
        var downgradedV5 = AdjustmentTransfer.Prepare(incompleteV5, Edit(new()), context);
        Check(downgradedV5.Settings.MasterRecipeID == null && downgradedV5.Look == null,
            "Incomplete v5 recipe downgrades to neutral instead of recipe-lut");

        // Strength-only transfer onto v5 target preserves unselected effective v5 controls
        var target = source.Clone(); target.Set(Parameter.Tint, 0); source.Set(Parameter.Strength, 1.0);
        var strengthOnly = AdjustmentTransfer.Capture(AdjustmentScope.Custom([F.Strength]), Edit(source, "recipe:" + v5.Id), context);
        var adjusted = AdjustmentTransfer.Prepare(strengthOnly, Edit(target, "recipe:" + v5.Id), context).Settings.Restore();
        Check(adjusted[Parameter.Strength] == 1.0 &&
            adjusted.RenderAtmosphere == target.RenderAtmosphere &&
            adjusted.RenderCalibration == target.RenderCalibration &&
            adjusted.RenderSelectiveColor == target.RenderSelectiveColor &&
            adjusted.RenderFilmOptics == target.RenderFilmOptics &&
            adjusted.RenderEffects == target.RenderEffects,
            "Strength-only transfer preserves unselected effective v5 controls");

        // Inversion onto v5 strength=0.5 target and rejection at strength=0
        var halfV5 = new Adjustments(); halfV5.ApplyMasterRecipe(v5); halfV5.ResolveWhiteBalance((5200, 10)); halfV5.Set(Parameter.Strength, 0.5);
        var plainSrc = new Adjustments {
            Atmosphere = new(Texture: 14),
            Calibration = new(ShadowTint: -10, RedHue: 16),
            SelectiveColor = new(SelectiveColorMethod.Absolute, new SelectiveColorBands { Reds = new(Cyan: -12, Yellow: 8) }),
            FilmOptics = new(HalationAmount: 20, BloomAmount: 15),
            Effects = new(GrainAmount: 22)
        };
        var invPayload = AdjustmentTransfer.Capture(
            AdjustmentScope.Custom([F.Texture, F.CalibrationShadowTint, F.CalibrationRedHue, F.SelectiveColor, F.HalationAmount, F.BloomAmount, F.GrainAmount]),
            Edit(plainSrc), context);
        var inverted = AdjustmentTransfer.Prepare(invPayload, Edit(halfV5, "recipe:" + v5.Id), context).Settings.Restore();
        Check(inverted.Atmosphere.Texture == 28 && inverted.Calibration.ShadowTint == -20 && inverted.Calibration.RedHue == 32 &&
            inverted.SelectiveColor.Method == SelectiveColorMethod.Absolute &&
            inverted.SelectiveColor.Bands.Reds == new SelectiveColorBand(-24, 0, 16, 0) &&
            inverted.FilmOptics.HalationAmount == 40 && inverted.FilmOptics.BloomAmount == 30 &&
            inverted.Effects.GrainAmount == 44 &&
            inverted.RenderSelectiveColor == plainSrc.SelectiveColor,
            "Transfer onto v5 strength=0.5 target inverts logical values cleanly");

        // Zero-strength v5 target rejects non-zero selective_color and v5 scalars
        var zeroV5 = new Adjustments(); zeroV5.ApplyMasterRecipe(v5); zeroV5.ResolveWhiteBalance((5200, 10)); zeroV5.Set(Parameter.Strength, 0.0);
        foreach (var field in new[] { F.SelectiveColor, F.Texture, F.CalibrationShadowTint, F.HalationAmount, F.BloomAmount, F.GrainAmount }) {
            var single = AdjustmentTransfer.Capture(AdjustmentScope.Custom([field]), Edit(plainSrc), context);
            try {
                _ = AdjustmentTransfer.Prepare(single, Edit(zeroV5, "recipe:" + v5.Id), context);
                throw new Exception("Zero-strength v5 target accepted non-zero " + field.ID());
            } catch (AdjustmentTransferException ex) {
                Check(ex.Failure == AdjustmentFailure.Unrepresentable && ex.Detail == field.ID(),
                    $"Zero-strength v5 target must reject {field.ID()} as Unrepresentable (got {ex.Failure}:{ex.Detail})");
            }
        }
        // Zero-band selectiveColor (even with Method=Absolute) IS representable at v5 strength=0
        var zeroBandSc = new Adjustments { SelectiveColor = new(SelectiveColorMethod.Absolute, new SelectiveColorBands()) };
        var zeroScPayload = AdjustmentTransfer.Capture(AdjustmentScope.Custom([F.SelectiveColor]), Edit(zeroBandSc), context);
        var zeroScApplied = AdjustmentTransfer.Prepare(zeroScPayload, Edit(zeroV5, "recipe:" + v5.Id), context).Settings.Restore();
        Check(zeroScApplied.SelectiveColor.Method == SelectiveColorMethod.Absolute && zeroScApplied.SelectiveColor.Bands.IsDefault,
            "Zero-band selectiveColor onto v5 strength=0 succeeds and preserves method");
    }
    private static void Transfer(MasterRecipe recipe)
    {
        var context = new AdjustmentTransferContext("source", true, new HashSet<string> { "recipe:" + recipe.Id },
            CameraWhiteBalance: (5200, 10));
        var identity = new OriginalIdentity("photo.ARW", 1, 2, 3);
        SavedEdit Edit(Adjustments value) => new(identity, value.Capture(), null);
        var source = new Adjustments(); source.ApplyMasterRecipe(recipe); source.ResolveWhiteBalance((5200, 10));
        var fields = new[] { F.BlackPoint, F.WhitePoint, F.Vibrance, F.Clarity, F.Dehaze, F.Curve, F.SCurve,
            F.GradingShadows, F.GradingMidtones, F.GradingHighlights };
        foreach (var strength in new[] { 0.0, 0.5, 1, 2 }) {
            source.Set(Parameter.Strength, strength);
            var partial = AdjustmentTransfer.Capture(AdjustmentScope.Custom(fields), Edit(source), context);
            var plain = AdjustmentTransfer.Prepare(partial, Edit(new()), context).Settings.Restore();
            Check(plain.MasterRecipeID == null && plain.ToneControls == source.RenderToneControls && plain.Atmosphere == source.RenderAtmosphere &&
                plain.ColorGrading == source.RenderGrading && plain.Curve == source.RenderCurve, "Partial v4 transfer materializes all new groups");
            var full = AdjustmentTransfer.Capture(AdjustmentScope.All, Edit(source), context);
            var copied = AdjustmentTransfer.Prepare(full, Edit(new()), context).Settings.Restore();
            Check(copied.MasterRecipeSettingsVersion == 4 && copied[Parameter.Strength] == strength &&
                copied.ToneControls == source.ToneControls && copied.ColorGrading == source.ColorGrading && copied.Curve == source.Curve,
                "Full v4 transfer keeps logical controls and version");
        }
        source.Set(Parameter.Strength, .5);
        var legacyFields = AdjustmentTransfer.Capture(AdjustmentScope.Custom(AdjustmentFields.RecipeDependencies), Edit(source), context);
        var separate = AdjustmentTransfer.Prepare(legacyFields, Edit(new()), context);
        Check(separate.Settings.MasterRecipeID == null && separate.Look == "recipe-lut:" + recipe.Id, "Incomplete v4 becomes an independent LUT");
        var target = source.Clone(); target.Set(Parameter.Tint, 0); source.Set(Parameter.Strength, 1);
        var strengthOnly = AdjustmentTransfer.Capture(AdjustmentScope.Custom([F.Strength]), Edit(source), context);
        var changed = AdjustmentTransfer.Prepare(strengthOnly, Edit(target), context).Settings.Restore();
        Check(changed.RenderToneControls == target.RenderToneControls && changed.RenderAtmosphere == target.RenderAtmosphere &&
            changed.RenderGrading == target.RenderGrading && changed.RenderCurve == target.RenderCurve,
            "Strength-only transfer preserves unselected effective refinements");
        var paramSource = new Adjustments {
            Curve = new(ToneCurveMode.Custom, ToneCurveShape.Identity.Points, parametric: new(Shadows: 40))
        };
        var zeroTarget = new Adjustments(); zeroTarget.ApplyMasterRecipe(recipe); zeroTarget.ResolveWhiteBalance((5200, 10));
        zeroTarget.Set(Parameter.Strength, 0);
        var paramPayload = AdjustmentTransfer.Capture(AdjustmentScope.Custom([F.Curve, F.CurveParametric]), Edit(paramSource), context);
        try {
            _ = AdjustmentTransfer.Prepare(paramPayload, Edit(zeroTarget), context);
            throw new Exception("Zero-strength parametric refinement accepted");
        } catch (AdjustmentTransferException ex) {
            Check(ex.Failure == AdjustmentFailure.Unrepresentable && ex.Detail == F.CurveParametric.ID(),
                "Zero-strength parametric refinement must report light.curve.parametric");
        }
        Console.WriteLine("PASS: v4 complete, partial and strength-only transfers");
    }
    private static void Check(bool condition, string message) { if (!condition) throw new Exception(message); }
}
