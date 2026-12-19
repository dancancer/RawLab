using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

public sealed class EditorToolModeTests
{
    private static EditorToolSelection InitialSelection =>
        new(EditorToolMode.Parameter, Parameter.Exposure, null, null, null, EditorAdjustmentTool.Vignette);

    [Fact]
    [Trait("Category", "Model")]
    public void EveryEditorAdjustmentToolMapsToAnExplicitMode()
    {
        var expectedNonParameterModes = new Dictionary<EditorAdjustmentTool, EditorToolMode>
        {
            [EditorAdjustmentTool.Film] = EditorToolMode.Film,
            [EditorAdjustmentTool.MasterRecipe] = EditorToolMode.MasterRecipe,
            [EditorAdjustmentTool.ColorGrading] = EditorToolMode.ColorGrading,
            [EditorAdjustmentTool.Hsl] = EditorToolMode.Hsl,
            [EditorAdjustmentTool.PointColor] = EditorToolMode.PointColor,
            [EditorAdjustmentTool.SelectiveColor] = EditorToolMode.SelectiveColor,
            [EditorAdjustmentTool.BwMixer] = EditorToolMode.BwMixer,
            [EditorAdjustmentTool.CameraCalibration] = EditorToolMode.CameraCalibration,
            [EditorAdjustmentTool.WhiteBalance] = EditorToolMode.WhiteBalance,
            [EditorAdjustmentTool.Denoise] = EditorToolMode.Denoise,
            [EditorAdjustmentTool.Vignette] = EditorToolMode.PhotoEffects,
            [EditorAdjustmentTool.Grain] = EditorToolMode.PhotoEffects,
            [EditorAdjustmentTool.Halation] = EditorToolMode.PhotoEffects,
            [EditorAdjustmentTool.Bloom] = EditorToolMode.PhotoEffects,
            [EditorAdjustmentTool.Geometry] = EditorToolMode.Geometry,
            [EditorAdjustmentTool.Lens] = EditorToolMode.Lens,
        };

        foreach (var tool in Enum.GetValues<EditorAdjustmentTool>())
        {
            var mode = EditorToolModeRules.ModeFor(tool);
            var expected = expectedNonParameterModes.GetValueOrDefault(tool, EditorToolMode.Parameter);
            Assert.Equal(expected, mode);
        }

        Assert.Throws<ArgumentOutOfRangeException>(() => EditorToolModeRules.ModeFor((EditorAdjustmentTool)999));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void SelectToolTransitionsAreMutuallyExclusiveAndPreserveParameterFallback()
    {
        var state = InitialSelection;
        Assert.Equal(EditorAdjustmentTool.Exposure, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.Contrast);
        Assert.Equal(EditorToolMode.Parameter, state.Mode);
        Assert.Equal(Parameter.Contrast, state.SelectedParameter);
        Assert.Equal(EditorAdjustmentTool.Contrast, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.BlackPoint);
        Assert.Equal(EditorToolMode.Parameter, state.Mode);
        Assert.Equal(ToneControlParameter.BlackPoint, state.SelectedToneParameter);
        Assert.Null(state.SelectedAtmosphereParameter);
        Assert.Null(state.SelectedHdrRenditionParameter);
        Assert.Equal(Parameter.Contrast, state.SelectedParameter);
        Assert.Equal(EditorAdjustmentTool.BlackPoint, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.Clarity);
        Assert.Equal(EditorToolMode.Parameter, state.Mode);
        Assert.Null(state.SelectedToneParameter);
        Assert.Equal(AtmosphereParameter.Clarity, state.SelectedAtmosphereParameter);
        Assert.Equal(EditorAdjustmentTool.Clarity, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.Texture);
        Assert.Equal(EditorToolMode.Parameter, state.Mode);
        Assert.Null(state.SelectedToneParameter);
        Assert.Equal(AtmosphereParameter.Texture, state.SelectedAtmosphereParameter);
        Assert.Equal(EditorAdjustmentTool.Texture, EditorToolModeRules.ResolveTool(state));

        foreach (var spec in AtmosphereSpec.All)
        {
            var tool = EditorAdjustmentRules.ToolFor(spec.Id);
            Assert.Equal(spec.Id, EditorAdjustmentRules.AtmosphereParameterFor(tool));
            Assert.Equal(EditorAdjustmentGroup.Effects, EditorAdjustmentRules.GroupFor(tool));
            Assert.False(string.IsNullOrWhiteSpace(Loc.Text(EditorAdjustmentRules.Title(tool))));
        }

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.HdrPeakLimit);
        Assert.Equal(EditorToolMode.Parameter, state.Mode);
        Assert.Null(state.SelectedAtmosphereParameter);
        Assert.Equal(HDRRenditionParameter.PeakLimitEV, state.SelectedHdrRenditionParameter);
        Assert.Equal(EditorAdjustmentTool.HdrPeakLimit, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.WhiteBalance);
        Assert.Equal(EditorToolMode.WhiteBalance, state.Mode);
        Assert.Null(state.SelectedHdrRenditionParameter);
        Assert.Equal(EditorAdjustmentTool.WhiteBalance, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.Grain);
        Assert.Equal(EditorToolMode.PhotoEffects, state.Mode);
        Assert.Equal(EditorAdjustmentTool.Grain, state.SelectedEffectTool);
        Assert.Equal(EditorAdjustmentTool.Grain, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.Vignette);
        Assert.Equal(EditorToolMode.PhotoEffects, state.Mode);
        Assert.Equal(EditorAdjustmentTool.Vignette, state.SelectedEffectTool);
        Assert.Equal(EditorAdjustmentTool.Vignette, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.Halation);
        Assert.Equal(EditorToolMode.PhotoEffects, state.Mode);
        Assert.Equal(EditorAdjustmentTool.Halation, state.SelectedEffectTool);
        Assert.Equal(EditorAdjustmentTool.Halation, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.Bloom);
        Assert.Equal(EditorToolMode.PhotoEffects, state.Mode);
        Assert.Equal(EditorAdjustmentTool.Bloom, state.SelectedEffectTool);
        Assert.Equal(EditorAdjustmentTool.Bloom, EditorToolModeRules.ResolveTool(state));

        foreach (var (tool, expectedMode) in new[]
        {
            (EditorAdjustmentTool.Film, EditorToolMode.Film),
            (EditorAdjustmentTool.MasterRecipe, EditorToolMode.MasterRecipe),
            (EditorAdjustmentTool.ColorGrading, EditorToolMode.ColorGrading),
            (EditorAdjustmentTool.Hsl, EditorToolMode.Hsl),
            (EditorAdjustmentTool.PointColor, EditorToolMode.PointColor),
            (EditorAdjustmentTool.SelectiveColor, EditorToolMode.SelectiveColor),
            (EditorAdjustmentTool.BwMixer, EditorToolMode.BwMixer),
            (EditorAdjustmentTool.CameraCalibration, EditorToolMode.CameraCalibration),
            (EditorAdjustmentTool.Denoise, EditorToolMode.Denoise),
        })
        {
            state = EditorToolModeRules.SelectTool(state, tool);
            Assert.Equal(expectedMode, state.Mode);
            Assert.Equal(tool, EditorToolModeRules.ResolveTool(state));
        }

        state = EditorToolModeRules.SelectTool(state, EditorAdjustmentTool.Saturation);
        Assert.Equal(EditorToolMode.Parameter, state.Mode);
        Assert.Equal(Parameter.Saturation, state.SelectedParameter);
        Assert.Equal(EditorAdjustmentTool.Saturation, EditorToolModeRules.ResolveTool(state));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void TransformTransitionsClearStaleNonTransformModesAndRestoreExposureOnEnd()
    {
        var state = EditorToolModeRules.SelectTool(InitialSelection, EditorAdjustmentTool.WhiteBalance);
        Assert.Equal(EditorToolMode.WhiteBalance, state.Mode);

        state = EditorToolModeRules.BeginTransform(state, TransformTool.Geometry);
        Assert.Equal(EditorToolMode.Geometry, state.Mode);
        Assert.Equal(EditorAdjustmentTool.Geometry, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.BeginTransform(state, TransformTool.Lens);
        Assert.Equal(EditorToolMode.Lens, state.Mode);
        Assert.Equal(EditorAdjustmentTool.Lens, EditorToolModeRules.ResolveTool(state));

        state = EditorToolModeRules.EndTransform(state);
        Assert.Equal(EditorToolMode.Parameter, state.Mode);
        Assert.Equal(Parameter.Exposure, state.SelectedParameter);
        Assert.Null(state.SelectedToneParameter);
        Assert.Null(state.SelectedAtmosphereParameter);
        Assert.Null(state.SelectedHdrRenditionParameter);
        Assert.Equal(EditorAdjustmentTool.Exposure, EditorToolModeRules.ResolveTool(state));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void GrainFormatPresetsAndFilmOpticsResetWorkCleanly()
    {
        var adj = new Adjustments();
        adj.EditingEffects = adj.EditingEffects.ApplyGrainFormatPreset(GrainFormatPreset.Film135);
        Assert.Equal(GrainFormatPreset.Film135, adj.EditingEffects.GrainFormatPreset);
        Assert.Equal(18, adj.EditingEffects.GrainSize);
        Assert.Equal(65, adj.EditingEffects.GrainRoughness);

        adj.SetGrainEffect(PhotoEffectParameter.GrainSize, 32);
        Assert.Equal(GrainFormatPreset.Custom, adj.EditingEffects.GrainFormatPreset);
        Assert.Equal(32, adj.EditingEffects.GrainSize);

        var optics = new FilmOpticsSettings(HalationAmount: 55, BloomAmount: 40);
        Assert.False(optics.IsHalationDefault);
        Assert.False(optics.IsBloomDefault);
        optics = optics.ResetHalation();
        Assert.True(optics.IsHalationDefault);
        Assert.False(optics.IsBloomDefault);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void GrainHalationAndBloomTrackAndResetIndependentlyWhileEffectsGroupResetsAll()
    {
        Assert.Equal(
            [
                EditorAdjustmentTool.Clarity,
                EditorAdjustmentTool.Dehaze,
                EditorAdjustmentTool.Texture,
                EditorAdjustmentTool.Vignette,
                EditorAdjustmentTool.Grain,
                EditorAdjustmentTool.Halation,
                EditorAdjustmentTool.Bloom
            ],
            EditorAdjustmentRules.Tools(EditorAdjustmentGroup.Effects));

        var identity = new OriginalIdentity("optics-target.jpg", 1, 2, 3);
        var adj = new Adjustments
        {
            ExposureMode = 2,
            Effects = new PhotoEffectsSettings(GrainAmount: 30),
            FilmOptics = new FilmOpticsSettings(HalationAmount: 45, HalationHue: -12, BloomAmount: 25, BloomRadius: 55)
        };
        Assert.False(adj.IsPhotoEffectToolDefault(PhotoEffectTool.Grain));
        Assert.False(adj.IsPhotoEffectToolDefault(PhotoEffectTool.Halation));
        Assert.False(adj.IsPhotoEffectToolDefault(PhotoEffectTool.Bloom));
        Assert.True(adj.IsPhotoEffectToolDefault(PhotoEffectTool.Vignette));

        var saved = new SavedEdit(identity, adj.Capture(), null);
        var effectsGroupScope = new EditorResetScope(EditorResetKind.Group, Group: EditorAdjustmentGroup.Effects);
        var grainScope = new EditorResetScope(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Grain);
        var halationScope = new EditorResetScope(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Halation);
        var bloomScope = new EditorResetScope(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Bloom);

        Assert.True(EditorAdjustmentRules.IsModified(effectsGroupScope, saved));
        Assert.True(EditorAdjustmentRules.IsModified(grainScope, saved));
        Assert.True(EditorAdjustmentRules.IsModified(halationScope, saved));
        Assert.True(EditorAdjustmentRules.IsModified(bloomScope, saved));

        // Resetting Grain leaves Halation and Bloom untouched
        var afterGrain = EditorAdjustmentRules.PrepareReset(grainScope, saved);
        Assert.Equal(EditorResetStatus.Ready, afterGrain.Status);
        Assert.False(EditorAdjustmentRules.IsModified(grainScope, afterGrain.Candidate!));
        Assert.True(EditorAdjustmentRules.IsModified(halationScope, afterGrain.Candidate!));
        Assert.True(EditorAdjustmentRules.IsModified(bloomScope, afterGrain.Candidate!));
        Assert.Equal(45, afterGrain.Candidate!.Settings.FilmOptics!.HalationAmount);
        Assert.Equal(25, afterGrain.Candidate!.Settings.FilmOptics!.BloomAmount);

        // Resetting Halation leaves Bloom untouched
        var afterHalation = EditorAdjustmentRules.PrepareReset(halationScope, afterGrain.Candidate!);
        Assert.Equal(EditorResetStatus.Ready, afterHalation.Status);
        Assert.False(EditorAdjustmentRules.IsModified(halationScope, afterHalation.Candidate!));
        Assert.True(EditorAdjustmentRules.IsModified(bloomScope, afterHalation.Candidate!));
        Assert.Equal(25, afterHalation.Candidate!.Settings.FilmOptics!.BloomAmount);

        // Resetting Bloom clears remaining FilmOptics and Effects group modification
        var afterBloom = EditorAdjustmentRules.PrepareReset(bloomScope, afterHalation.Candidate!);
        Assert.Equal(EditorResetStatus.Ready, afterBloom.Status);
        Assert.Null(afterBloom.Candidate!.Settings.FilmOptics);
        Assert.False(EditorAdjustmentRules.IsModified(bloomScope, afterBloom.Candidate!));
        Assert.False(EditorAdjustmentRules.IsModified(effectsGroupScope, afterBloom.Candidate!));

        // Effects group reset clears Grain + Halation + Bloom together
        var groupReset = EditorAdjustmentRules.PrepareReset(effectsGroupScope, saved);
        Assert.Equal(EditorResetStatus.Ready, groupReset.Status);
        Assert.True(groupReset.RequiresConfirmation);
        Assert.Null(groupReset.Candidate!.Settings.FilmOptics);
        Assert.False(EditorAdjustmentRules.IsModified(effectsGroupScope, groupReset.Candidate!));

        // HDR editing disables Halation/Bloom modification and preserves dormant SDR FilmOptics
        adj.HDR = new HDRSettings { Mode = HDRMode.Hdr };
        Assert.True(adj.IsPhotoEffectToolDefault(PhotoEffectTool.Halation));
        Assert.True(adj.IsPhotoEffectToolDefault(PhotoEffectTool.Bloom));
        var hdrSaved = new SavedEdit(identity, adj.Capture(), null);
        Assert.False(EditorAdjustmentRules.IsModified(halationScope, hdrSaved));
        Assert.False(EditorAdjustmentRules.IsModified(bloomScope, hdrSaved));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void CollapsedSummaryFormatsEveryModifiedToolWithTabularReadouts()
    {
        var adj = new Adjustments { ExposureMode = 2 };
        adj.Set(Parameter.Exposure, 0.7);
        adj.Set(Parameter.Highlights, ParameterSpec.All[(int)Parameter.Highlights].ToCanonical(18));
        adj.Set(Parameter.Temperature, 5400);
        adj.Set(Parameter.Tint, 6);
        adj.PointColor = new PointColorSettings(
        [
            new PointColorSwatch(SrcHue: 20, SrcSaturation: 0.5, SrcLuminance: 0.5, HueShift: 10),
            new PointColorSwatch(SrcHue: 180, SrcSaturation: 0.4, SrcLuminance: 0.6, SaturationShift: -15)
        ]);
        adj.Hsl = new HslSettings().WithValue(1, 0, 20).WithValue(0, 4, -15);
        adj.BwMixer = new BwMixerSettings { Enabled = true };
        adj.EditingCurve = new ToneCurveSettings(
            ToneCurveMode.Custom,
            [new(0, 0), new(0.3, 0.2), new(1, 1)]);
        adj.FilmOptics = new FilmOpticsSettings(HalationAmount: 35, BloomAmount: 0, BloomRadius: 60);

        Assert.Equal("+0.70 EV", EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.Exposure, adj));
        Assert.Equal("+18%", EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.Highlights, adj));
        Assert.Equal("5400 K · +6", EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.WhiteBalance, adj));
        Assert.Equal(Loc.Format("{0} 色板", 2), EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.PointColor, adj));
        Assert.Equal(Loc.Format("{0} 通道", 2), EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.Hsl, adj));
        Assert.Equal(Loc.Text("已开启"), EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.BwMixer, adj));
        Assert.Equal(Loc.Text("自定义"), EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.ToneCurve, adj));
        Assert.Equal("+35", EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.Halation, adj));
        Assert.Equal(Loc.Text("自定义"), EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.Bloom, adj));
        Assert.Equal("Velvia", EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.Film, adj, "Velvia"));
    }
}