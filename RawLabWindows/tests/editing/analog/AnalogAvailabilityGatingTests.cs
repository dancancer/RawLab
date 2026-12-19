using System.Text.Json;
using System.Text.Json.Nodes;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

// 开源构建（没有 Analog 引擎）不暴露物理柔光镜 / 胶片显影；有引擎时行为不变。
[Trait("Category", "Model")]
public sealed class AnalogAvailabilityGatingTests
{
    private static readonly AdjustmentField[] AnalogFields = [AdjustmentField.OpticalDiffusion, AdjustmentField.FilmEmulsion];
    private static readonly OriginalIdentity Identity = new("gating.ARW", 1, 2, 3);

    private static JsonElement Diffusion(double intensity, bool enabled = true) =>
        new OpticalDiffusionSettings(Enabled: enabled, Intensity: intensity).ToJsonElement();
    private static JsonElement Emulsion(double strength, bool enabled = true) =>
        new FilmEmulsionSettings(Enabled: enabled, Strength: strength).ToJsonElement();

    [Fact]
    public void ScopeFieldsHideAnalogOnlyWhenEngineIsMissing()
    {
        var (allowed, defaults) = AdjustmentScopeEditor.ScopeFields(hdr: false, cameraRaw: false, analogAvailable: false);
        Assert.All(AnalogFields, f => { Assert.DoesNotContain(f, allowed); Assert.DoesNotContain(f, defaults); });
        Assert.Equal(AdjustmentFields.All.Count - 2, allowed.Count);

        var (allowedOn, defaultsOn) = AdjustmentScopeEditor.ScopeFields(hdr: false, cameraRaw: false, analogAvailable: true);
        Assert.All(AnalogFields, f => { Assert.Contains(f, allowedOn); Assert.Contains(f, defaultsOn); });
        Assert.Equal(AdjustmentFields.All.Count, allowedOn.Count);
    }

    [StaFact]
    public void ScopeEditorCheckboxesFollowAvailability()
    {
        var off = new AdjustmentScopeEditor("gating.off", analogAvailable: false);
        Assert.All(AnalogFields, f => Assert.DoesNotContain(f, off.Fields.Keys));
        var on = new AdjustmentScopeEditor("gating.on", analogAvailable: true);
        Assert.All(AnalogFields, f => Assert.Contains(f, on.Fields.Keys));
    }

    [Fact]
    public void CaptureDropsAnalogFieldsWhenUnavailable()
    {
        var adjustments = new Adjustments();
        adjustments.Set(Parameter.Exposure, 0.5);
        var source = new SavedEdit(Identity, adjustments.Capture() with { OpticalDiffusion = Diffusion(1.25), FilmEmulsion = Emulsion(0.8) }, null);
        foreach (var scope in new[] { AdjustmentScope.All, AdjustmentScope.Modified, AdjustmentScope.Custom(AdjustmentFields.All) })
        {
            var off = AdjustmentTransfer.Capture(scope, source, new("gating.ARW", true, AnalogAvailable: false));
            Assert.All(AnalogFields, f => Assert.DoesNotContain(f, off.Fields));
            Assert.Contains(AdjustmentField.Exposure, off.Fields);
        }
        var on = AdjustmentTransfer.Capture(AdjustmentScope.Custom(AdjustmentFields.All), source, new("gating.ARW", true, AnalogAvailable: true));
        Assert.All(AnalogFields, f => Assert.Contains(f, on.Fields));
    }

    [Fact]
    public void CaptureOfOnlyAnalogChangesIsAnEmptyScopeWithoutEngine()
    {
        var source = new SavedEdit(Identity, new Adjustments().Capture() with { OpticalDiffusion = Diffusion(1.25), FilmEmulsion = Emulsion(0.8) }, null);
        var error = Assert.Throws<AdjustmentTransferException>(() =>
            AdjustmentTransfer.Capture(AdjustmentScope.Modified, source, new("gating.ARW", true, AnalogAvailable: false)));
        Assert.Equal(AdjustmentFailure.EmptyScope, error.Failure);
        Assert.All(AnalogFields, f => Assert.Contains(f,
            AdjustmentTransfer.Capture(AdjustmentScope.Modified, source, new("gating.ARW", true, AnalogAvailable: true)).Fields));
    }

    [Fact]
    public void ApplyLeavesTargetAnalogUntouchedWhenUnavailableAndReplacesItWhenAvailable()
    {
        var source = new SavedEdit(Identity, new Adjustments().Capture() with { OpticalDiffusion = Diffusion(1.25), FilmEmulsion = Emulsion(0.8) }, null);
        var targetSettings = new Adjustments().Capture() with { OpticalDiffusion = Diffusion(0.5), FilmEmulsion = Emulsion(0.4) };
        var target = new SavedEdit(Identity, targetSettings, null);
        var payload = AdjustmentTransfer.Capture(AdjustmentScope.Custom([.. AnalogFields, AdjustmentField.Exposure]), source,
            new("gating.ARW", true, AnalogAvailable: true));
        Assert.All(AnalogFields, f => Assert.Contains(f, payload.Fields));

        var off = AdjustmentTransfer.Prepare(payload, target, new("gating.ARW", true, AnalogAvailable: false));
        Assert.Equal(OpticalDiffusionSettings.FromJson(targetSettings.OpticalDiffusion), OpticalDiffusionSettings.FromJson(off.Settings.OpticalDiffusion));
        Assert.Equal(FilmEmulsionSettings.FromJson(targetSettings.FilmEmulsion), FilmEmulsionSettings.FromJson(off.Settings.FilmEmulsion));

        var on = AdjustmentTransfer.Prepare(payload, target, new("gating.ARW", true, AnalogAvailable: true));
        Assert.Equal(1.25, OpticalDiffusionSettings.FromJson(on.Settings.OpticalDiffusion).Intensity);
        Assert.Equal(0.8, FilmEmulsionSettings.FromJson(on.Settings.FilmEmulsion).Strength);
    }

    [Fact]
    public void SummaryHidesAnalogFieldsWhenUnavailable()
    {
        var source = new SavedEdit(Identity, new Adjustments().Capture() with { OpticalDiffusion = Diffusion(1.25), FilmEmulsion = Emulsion(0.8) }, null);
        var payload = AdjustmentTransfer.Capture(AdjustmentScope.Custom([.. AnalogFields, AdjustmentField.Exposure]), source,
            new("gating.ARW", true, AnalogAvailable: true));
        var culture = System.Globalization.CultureInfo.InvariantCulture;
        var off = new AdjustmentSummary(payload, culture, key => key, analogAvailable: false);
        Assert.Equal(1, off.Count);
        Assert.DoesNotContain(off.Groups.SelectMany(g => g.Fields), f => AnalogFields.Contains(f));
        var on = new AdjustmentSummary(payload, culture, key => key, analogAvailable: true);
        Assert.Equal(3, on.Count);
    }

    [Fact]
    public void DormantAnalogParametersDoNotMarkLooksGroupModifiedWithoutEngine()
    {
        // enabled=false 但参数非默认：仍属于“休眠”的 Analog 数据。
        var settings = new Adjustments().Capture() with { OpticalDiffusion = Diffusion(1.25, enabled: false), FilmEmulsion = Emulsion(0.8, enabled: false) };
        var edit = new SavedEdit(Identity, settings, null);
        var looks = new EditorResetScope(EditorResetKind.Group, EditorAdjustmentGroup.Looks);
        var all = new EditorResetScope(EditorResetKind.All);
        Assert.False(EditorAdjustmentRules.IsModified(looks, edit, analogAvailable: false));
        Assert.False(EditorAdjustmentRules.IsModified(all, edit, analogAvailable: false));
        Assert.True(EditorAdjustmentRules.IsModified(looks, edit, analogAvailable: true));
    }

    [Fact]
    public void Stage4ProbeKeepsOpticalDiffusionAndStripsFilmEmulsion()
    {
        var adjustments = Adjustments.FromSnapshot(new Adjustments().Capture() with
        {
            OpticalDiffusion = Diffusion(1.25), FilmEmulsion = Emulsion(0.8)
        });
        var probe = JsonNode.Parse(CanonicalEditRecipe.EncodeStage4ProbeState(adjustments, isRaster: false))!.AsObject();
        Assert.NotNull(probe["edits"]!["optical_diffusion"]);
        Assert.Null(probe["edits"]!["film_emulsion"]);
    }

    private static SavedEdit DormantAnalogEdit(double exposure = 0)
    {
        var adjustments = new Adjustments();
        if (exposure != 0) adjustments.Set(Parameter.Exposure, exposure);
        return new SavedEdit(Identity, adjustments.Capture() with { OpticalDiffusion = Diffusion(1.25), FilmEmulsion = Emulsion(0.8) }, null);
    }

    [Fact]
    public void ResetKeepsStoredAnalogWithoutEngineAndClearsItWithEngine()
    {
        var edit = DormantAnalogEdit(exposure: 0.5);
        foreach (var scope in new[] {
            new EditorResetScope(EditorResetKind.Group, EditorAdjustmentGroup.Looks),
            new EditorResetScope(EditorResetKind.All),
            new EditorResetScope(EditorResetKind.Group, EditorAdjustmentGroup.Light),
            new EditorResetScope(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Film) })
        {
            var off = EditorAdjustmentRules.PrepareReset(scope, edit, analogAvailable: false);
            if (off.Status == EditorResetStatus.NoChange) continue;
            Assert.Equal(EditorResetStatus.Ready, off.Status);
            Assert.Equal(edit.Settings.OpticalDiffusion?.GetRawText(), off.Candidate!.Settings.OpticalDiffusion?.GetRawText());
            Assert.Equal(edit.Settings.FilmEmulsion?.GetRawText(), off.Candidate.Settings.FilmEmulsion?.GetRawText());
        }
        // 只有 Analog 数据：无引擎时外观组复位无事可做；有引擎时被清掉。
        var analogOnly = DormantAnalogEdit();
        var looks = new EditorResetScope(EditorResetKind.Group, EditorAdjustmentGroup.Looks);
        Assert.Equal(EditorResetStatus.NoChange, EditorAdjustmentRules.PrepareReset(looks, analogOnly, analogAvailable: false).Status);
        var on = EditorAdjustmentRules.PrepareReset(looks, analogOnly, analogAvailable: true);
        Assert.Equal(EditorResetStatus.Ready, on.Status);
        Assert.Null(on.Candidate!.Settings.OpticalDiffusion);
        Assert.Null(on.Candidate.Settings.FilmEmulsion);
        var allOn = EditorAdjustmentRules.PrepareReset(new(EditorResetKind.All), edit, analogAvailable: true);
        Assert.Null(allOn.Candidate!.Settings.OpticalDiffusion);
        Assert.Null(allOn.Candidate.Settings.FilmEmulsion);
        var allOff = EditorAdjustmentRules.PrepareReset(new(EditorResetKind.All), edit, analogAvailable: false);
        Assert.NotNull(allOff.Candidate!.Settings.OpticalDiffusion);
        Assert.NotNull(allOff.Candidate.Settings.FilmEmulsion);
        Assert.Equal(0.0, allOff.Candidate.Settings.Restore()[Parameter.Exposure]);
    }

    [Fact]
    public void EditedBadgeIgnoresAnalogOnlyPhotosWithoutEngine()
    {
        var state = new PhotoEditState(Identity, DormantAnalogEdit());
        Assert.False(EditedPhotoPreviewKey.IsEdited(state, analogAvailable: false));
        Assert.True(EditedPhotoPreviewKey.IsEdited(state, analogAvailable: true));
        var withExposure = new PhotoEditState(Identity, DormantAnalogEdit(exposure: 0.5));
        Assert.True(EditedPhotoPreviewKey.IsEdited(withExposure, analogAvailable: false));
    }
}
