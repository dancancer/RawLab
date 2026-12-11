using System.Text.Json;
using System.Text.Json.Nodes;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

// 走真正的原生 SQLite 存储（Edits 目录 + sony2fuji.dll）。原生库不可用时直接失败，不静默跳过。
[Trait("Category", "Native")]
[Trait("Suite", "default")]
public sealed class AnalogNativeStoreTests
{
    private static readonly JsonElement Diffusion = new OpticalDiffusionSettings(Enabled: true, Intensity: 1.25).ToJsonElement();
    private static readonly JsonElement Emulsion = new FilmEmulsionSettings(Enabled: true, Strength: 0.8).ToJsonElement();

    private static (string Root, string EditsDir, string Photo, OriginalIdentity Identity) Setup()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be loaded in Native tests.");
        var root = Path.Combine(Path.GetTempPath(), "rawlab-analog-native-" + Guid.NewGuid().ToString("N"));
        var editsDir = Path.Combine(root, "Edits");
        Directory.CreateDirectory(editsDir);
        var photo = Path.Combine(root, "a.jpg");
        File.WriteAllBytes(photo, [0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10]);
        return (root, editsDir, photo, OriginalIdentity.Read(photo));
    }

    private static void NativeUpsert(string root, string key, string recordJson)
    {
        Assert.Equal(0, Native.sony2fuji_store_open(root, Native.StorePlatformWindows, out var store));
        try { Assert.Equal(0, Native.sony2fuji_edits_upsert(store, key, recordJson)); }
        finally { Native.sony2fuji_store_close(store); }
    }

    private static JsonNode NativeRow(string root, string key)
    {
        Assert.Equal(0, Native.sony2fuji_store_open(root, Native.StorePlatformWindows, out var store));
        try {
            Native.DcpBlob blob = default;
            Assert.Equal(0, Native.sony2fuji_edits_get(store, key, 0, out var found, ref blob));
            var text = Native.ConsumeBlobUtf8(ref blob);
            Assert.Equal(1, found);
            return JsonNode.Parse(text)!;
        } finally { Native.sony2fuji_store_close(store); }
    }

    private static void AssertNoAnalogInUnknownSlices(JsonNode row)
    {
        var text = row["unknown_slices"]?.ToJsonString() ?? "";
        foreach (var name in new[] { "OpticalDiffusion", "FilmEmulsion", "opticalDiffusion", "filmEmulsion" })
            Assert.DoesNotContain(name, text);
    }

    [Fact]
    public void NativeStoreRecordWithAnalogSurvivesSavingOtherAdjustments()
    {
        var (root, editsDir, photo, identity) = Setup();
        try {
            // 与 EditStore 一致：Windows 记录（PascalCase）经原生 upsert 写入，再由原生行重建读回。
            var seeded = new SavedEdit(identity, new Adjustments().Capture() with { OpticalDiffusion = Diffusion, FilmEmulsion = Emulsion }, null);
            NativeUpsert(root, identity.Path, JsonSerializer.Serialize(seeded));
            AssertNoAnalogInUnknownSlices(NativeRow(root, identity.Path));

            using (var store = new EditStore(editsDir)) {
                Assert.True(store.IsNativeSqliteBacked);
                var state = store.ReadState(photo);
                Assert.NotNull(state.Edit!.Settings.OpticalDiffusion);
                Assert.NotNull(state.Edit.Settings.FilmEmulsion);
                var adjustments = state.Edit.Settings.Restore();
                adjustments.Set(Parameter.Exposure, 0.75);
                store.Save(photo, adjustments.Capture(), null);
            }

            var row = NativeRow(root, identity.Path);
            AssertNoAnalogInUnknownSlices(row);
            Assert.Contains("opticalDiffusion", row.ToJsonString());
            Assert.Contains("filmEmulsion", row.ToJsonString());
            using var reopened = new EditStore(editsDir);
            var after = reopened.ReadState(photo).Edit!.Settings;
            Assert.Equal(0.75, after.Restore()[Parameter.Exposure], 4);
            Assert.Equal(1.25, OpticalDiffusionSettings.FromJson(after.OpticalDiffusion).Intensity);
            Assert.Equal(0.8, FilmEmulsionSettings.FromJson(after.FilmEmulsion).Strength);
        } finally { Directory.Delete(root, true); }
    }

    [Fact]
    public void NativeStoreClearingAnalogRemovesItInsteadOfResurrecting()
    {
        var (root, editsDir, photo, identity) = Setup();
        try {
            using var store = new EditStore(editsDir);
            Assert.True(store.IsNativeSqliteBacked);
            store.Save(photo, new Adjustments().Capture() with { OpticalDiffusion = Diffusion, FilmEmulsion = Emulsion }, null);
            Assert.Contains("opticalDiffusion", NativeRow(root, identity.Path).ToJsonString());

            // 关闭：块置空保存。
            store.Save(photo, new Adjustments().Capture() with { OpticalDiffusion = null, FilmEmulsion = null }, null);
            var cleared = NativeRow(root, identity.Path);
            foreach (var name in new[] { "OpticalDiffusion", "FilmEmulsion", "opticalDiffusion", "filmEmulsion" })
                Assert.DoesNotContain(name, cleared.ToJsonString());
            using (var reopened = new EditStore(editsDir)) {
                var settings = reopened.ReadState(photo).Edit?.Settings;
                Assert.Null(settings?.OpticalDiffusion);
                Assert.Null(settings?.FilmEmulsion);
            }
        } finally { Directory.Delete(root, true); }
    }

    // 重置：走界面“全部重置”的同一入口 EditorAdjustmentRules.PrepareReset(All)，再把候选记录存进原生库。
    // 有 Analog 引擎时两块随其他调整一起清掉且不能复活；没有引擎时两块对用户不可见，重置必须原样保留。
    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public void NativeStoreResetAllThroughPrepareResetFollowsAnalogAvailability(bool analogAvailable)
    {
        var (root, editsDir, photo, identity) = Setup();
        try {
            using (var store = new EditStore(editsDir)) {
                Assert.True(store.IsNativeSqliteBacked);
                var adjustments = new Adjustments();
                adjustments.Set(Parameter.Exposure, 0.75);
                store.Save(photo, adjustments.Capture() with { OpticalDiffusion = Diffusion, FilmEmulsion = Emulsion }, null);

                var reset = EditorAdjustmentRules.PrepareReset(new(EditorResetKind.All), store.ReadState(photo).Edit!, analogAvailable);
                Assert.Equal(EditorResetStatus.Ready, reset.Status);
                store.Save(photo, reset.Candidate!.Settings, reset.Candidate.Look);
            }

            var row = NativeRow(root, identity.Path);
            AssertNoAnalogInUnknownSlices(row);
            using var reopened = new EditStore(editsDir);
            var settings = reopened.ReadState(photo).Edit!.Settings;
            Assert.Equal(0.0, settings.Restore()[Parameter.Exposure], 4);
            if (analogAvailable) {
                foreach (var name in new[] { "OpticalDiffusion", "FilmEmulsion", "opticalDiffusion", "filmEmulsion" })
                    Assert.DoesNotContain(name, row.ToJsonString());
                Assert.Null(settings.OpticalDiffusion);
                Assert.Null(settings.FilmEmulsion);
            } else {
                Assert.Contains("opticalDiffusion", row.ToJsonString());
                Assert.Contains("filmEmulsion", row.ToJsonString());
                Assert.Equal(1.25, OpticalDiffusionSettings.FromJson(settings.OpticalDiffusion).Intensity);
                Assert.Equal(0.8, FilmEmulsionSettings.FromJson(settings.FilmEmulsion).Strength);
            }
        } finally { Directory.Delete(root, true); }
    }
}
