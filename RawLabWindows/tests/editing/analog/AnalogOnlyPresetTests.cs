using System.Globalization;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

// 只含 Analog 字段的预设在没有引擎的构建里必须能列出、能摘要，不能抛 EmptyScope；项数与摘要一致。
[Trait("Category", "Model")]
public sealed class AnalogOnlyPresetSummaryTests
{
    private static readonly OriginalIdentity Identity = new("preset.ARW", 1, 2, 3);
    private static JsonElement Diffusion() => new OpticalDiffusionSettings(Enabled: true).ToJsonElement();
    private static JsonElement Emulsion() => new FilmEmulsionSettings(Enabled: true).ToJsonElement();

    internal static AdjustmentPayload AnalogOnly() => new(new AdjustmentSource("preset:analog", true, 3),
        new Dictionary<AdjustmentField, JsonElement> {
            [AdjustmentField.OpticalDiffusion] = Diffusion(), [AdjustmentField.FilmEmulsion] = Emulsion() });
    internal static AdjustmentPayload Mixed() => new(new AdjustmentSource("preset:mixed", true, 3),
        new Dictionary<AdjustmentField, JsonElement> {
            [AdjustmentField.Exposure] = AdjustmentPayload.Value(0.5),
            [AdjustmentField.OpticalDiffusion] = Diffusion(), [AdjustmentField.FilmEmulsion] = Emulsion() });

    [Fact]
    public void SummaryOfAnalogOnlyPayloadDoesNotThrowWithoutEngine()
    {
        var culture = CultureInfo.InvariantCulture;
        var off = new AdjustmentSummary(AnalogOnly(), culture, key => key, analogAvailable: false);
        Assert.Equal(0, off.Count);
        Assert.Equal(0, off.FieldCount);
        Assert.Empty(off.Groups);
        Assert.False(off.IncludesGeometry);
        var on = new AdjustmentSummary(AnalogOnly(), culture, key => key, analogAvailable: true);
        Assert.Equal(2, on.Count);
    }

    [Fact]
    public void SummaryOfMixedPayloadCountsOnlyVisibleFields()
    {
        var off = new AdjustmentSummary(Mixed(), CultureInfo.InvariantCulture, key => key, analogAvailable: false);
        Assert.Equal(1, off.FieldCount);
        Assert.Equal(1, off.Count);
        Assert.Equal([AdjustmentField.Exposure], off.Groups.SelectMany(g => g.Fields).ToArray());
    }

    [Fact]
    public void PrepareOfAnalogOnlyPayloadWithoutEngineFailsAsNormalTransferError()
    {
        var target = new SavedEdit(Identity, new Adjustments().Capture(), null);
        var error = Assert.Throws<AdjustmentTransferException>(() =>
            AdjustmentTransfer.Prepare(AnalogOnly(), target, new("preset.ARW", true, AnalogAvailable: false)));
        Assert.Equal(AdjustmentFailure.EmptyScope, error.Failure);
    }

    [StaFact]
    public void QuickPresetListBuildsWithAnalogOnlyPresetWithoutEngine()
    {
        Assert.False(AnalogBridge.IsAvailable, "测试宿主不应注册 Analog 引擎");
        var presets = new[] {
            new AdjustmentPreset("11111111-1111-4111-8111-111111111111", "Analog only", 1, 1, AnalogOnly()),
            new AdjustmentPreset("22222222-2222-4222-8222-222222222222", "Mixed", 1, 1, Mixed()) };
        var view = QuickPresetView.Build(presets, null, new QuickPresetState(), (_, _) => null,
            () => { }, () => { }, () => { }, _ => { }, _ => { }, () => { }, () => { });
        Assert.NotNull(view);
    }

    [StaFact]
    public void PresetLibraryDialogListsAnalogOnlyAndMixedPresetsWithVisibleCounts()
    {
        Assert.False(AnalogBridge.IsAvailable, "测试宿主不应注册 Analog 引擎");
        var root = Path.Combine(Path.GetTempPath(), "rawlab-analog-preset-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try {
            using var store = new AdjustmentPresetStore(Path.Combine(root, "Presets"));
            var only = store.Create("Analog only", AnalogOnly());
            var mixed = store.Create("Mixed", Mixed());
            var owner = new Window { ShowInTaskbar = false, Left = -20000, Top = -20000, Width = 100, Height = 100 };
            owner.Show();
            var dialog = new AdjustmentPresetLibraryDialog(owner, store, canUsePhoto: true);
            try {
                Assert.True(dialog.CreateButtonForTests.IsEnabled);
                Assert.Equal(Loc.Format("已选 {0} 项", 0), HeaderOf(dialog, only.ID));
                Assert.Equal(Loc.Format("已选 {0} 项", 1), HeaderOf(dialog, mixed.ID));
            } finally { dialog.Close(); owner.Close(); }
        } finally { Directory.Delete(root, true); }
    }

    private static string HeaderOf(DependencyObject dialog, string id)
    {
        foreach (var expander in Descendants(dialog).OfType<Expander>())
            if (System.Windows.Automation.AutomationProperties.GetAutomationId(expander) == "preset.summary." + id)
                return Assert.IsType<TextBlock>(expander.Header).Text;
        throw new Xunit.Sdk.XunitException("未找到预设摘要折叠头 " + id);
    }
    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        foreach (var child in LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>()) {
            yield return child;
            foreach (var nested in Descendants(child)) yield return nested;
        }
    }

    [Fact]
    public void EditedPreviewKeyIncludesEngineAvailabilityOnlyWhenAnalogIsEnabled()
    {
        PhotoEditState State(AdjustmentSnapshot settings) => new(Identity, new SavedEdit(Identity, settings, null));
        var plain = new Adjustments(); plain.Set(Parameter.Exposure, 0.5);
        var plainState = State(plain.Capture());
        Assert.Equal(EditedPhotoPreviewKey.Create(plainState, null, analogAvailable: true),
            EditedPhotoPreviewKey.Create(plainState, null, analogAvailable: false));
        var dormant = State(plain.Capture() with { OpticalDiffusion = new OpticalDiffusionSettings(Enabled: false).ToJsonElement() });
        Assert.Equal(EditedPhotoPreviewKey.Create(dormant, null, analogAvailable: true),
            EditedPhotoPreviewKey.Create(dormant, null, analogAvailable: false));
        foreach (var settings in new[] {
            plain.Capture() with { OpticalDiffusion = Diffusion() },
            plain.Capture() with { FilmEmulsion = Emulsion() } }) {
            var state = State(settings);
            Assert.NotEqual(EditedPhotoPreviewKey.Create(state, null, analogAvailable: true),
                EditedPhotoPreviewKey.Create(state, null, analogAvailable: false));
        }
    }
}
