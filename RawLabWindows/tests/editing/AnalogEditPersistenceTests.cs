using System.Text.Json;
using System.Text.Json.Nodes;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

// C++ 存储层（edit_store_sqlite.cpp / gui_store.cpp）读写 PascalCase 的 OpticalDiffusion / FilmEmulsion；
// Windows 侧键名必须一致，否则跨进程同步丢数、无法关闭 Analog。
[Trait("Category", "Model")]
public sealed class AnalogEditPersistenceTests
{
    private static readonly JsonElement Diffusion = new OpticalDiffusionSettings(Enabled: true).ToJsonElement();
    private static readonly JsonElement Emulsion = new FilmEmulsionSettings(Enabled: true).ToJsonElement();

    private static string TempRoot()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-analog-persist-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        return root;
    }

    private static JsonObject ReadSettings(string storeDirectory, string photo) =>
        JsonNode.Parse(File.ReadAllText(Path.Combine(storeDirectory, "edits.json")))!
            ["Records"]![Path.GetFullPath(photo)]!["Settings"]!.AsObject();

    [Fact]
    public void SnapshotSerializesAnalogBlocksWithPascalCaseKeysKnownToTheStore()
    {
        var snapshot = new Adjustments().Capture() with { OpticalDiffusion = Diffusion, FilmEmulsion = Emulsion };
        var keys = JsonNode.Parse(JsonSerializer.Serialize(snapshot))!.AsObject().Select(pair => pair.Key).ToArray();
        Assert.Contains("OpticalDiffusion", keys);
        Assert.Contains("FilmEmulsion", keys);
        Assert.DoesNotContain("opticalDiffusion", keys);
        Assert.DoesNotContain("filmEmulsion", keys);
        // 每个序列化键都必须被 KnownSnapshotKeys 识别，否则 MergePreservedUnknownProperties 会把它当未知字段复活。
        Assert.All(keys, key => Assert.Contains(key, EditStore.KnownSnapshotKeys));
    }

    [Fact]
    public void JsonPathRecordWithPascalCaseAnalogSurvivesSavingOtherAdjustments()
    {
        var root = TempRoot();
        try
        {
            var photo = Path.Combine(root, "a.dng");
            File.WriteAllText(photo, "x");
            var dir = Path.Combine(root, "json-edits");
            var store = new EditStore(dir);
            Assert.False(store.IsNativeSqliteBacked);
            store.Save(photo, new Adjustments().Capture(), null);

            var editsPath = Path.Combine(dir, "edits.json");
            var registry = JsonNode.Parse(File.ReadAllText(editsPath))!;
            var settings = registry["Records"]![Path.GetFullPath(photo)]!["Settings"]!.AsObject();
            settings["OpticalDiffusion"] = JsonNode.Parse(Diffusion.GetRawText());
            settings["FilmEmulsion"] = JsonNode.Parse(Emulsion.GetRawText());
            File.WriteAllText(editsPath, registry.ToJsonString());

            var reopened = new EditStore(dir);
            var state = reopened.ReadState(photo);
            Assert.NotNull(state.Edit!.Settings.OpticalDiffusion);
            Assert.NotNull(state.Edit.Settings.FilmEmulsion);

            var adjustments = state.Edit.Settings.Restore();
            adjustments.Set(Parameter.Exposure, 0.75);
            reopened.Save(photo, adjustments.Capture(), null);

            var saved = ReadSettings(dir, photo);
            Assert.NotNull(saved["OpticalDiffusion"]);
            Assert.NotNull(saved["FilmEmulsion"]);
            Assert.Null(saved["opticalDiffusion"]);
            Assert.Null(saved["filmEmulsion"]);
        }
        finally { Directory.Delete(root, true); }
    }

    [Fact]
    public void JsonPathClearingAnalogBlocksRemovesThemInsteadOfResurrectingOldRecord()
    {
        var root = TempRoot();
        try
        {
            var photo = Path.Combine(root, "b.dng");
            File.WriteAllText(photo, "x");
            var dir = Path.Combine(root, "json-edits");
            var store = new EditStore(dir);
            Assert.False(store.IsNativeSqliteBacked);
            store.Save(photo, new Adjustments().Capture() with { OpticalDiffusion = Diffusion, FilmEmulsion = Emulsion }, null);
            Assert.NotNull(ReadSettings(dir, photo)["OpticalDiffusion"]);

            store.Save(photo, new Adjustments().Capture() with { OpticalDiffusion = null, FilmEmulsion = null }, null);
            var saved = ReadSettings(dir, photo);
            Assert.Null(saved["OpticalDiffusion"]);
            Assert.Null(saved["FilmEmulsion"]);
            Assert.Null(saved["opticalDiffusion"]);
            Assert.Null(saved["filmEmulsion"]);
            var state = new EditStore(dir).ReadState(photo);
            Assert.Null(state.Edit?.Settings.OpticalDiffusion);
            Assert.Null(state.Edit?.Settings.FilmEmulsion);
        }
        finally { Directory.Delete(root, true); }
    }

    [Fact]
    public void NativeRowRebuildWithoutBridgeSliceKeepsAnalogBlocks()
    {
        var root = TempRoot();
        try
        {
            var photo = Path.Combine(root, "c.dng");
            File.WriteAllText(photo, "x");
            var identity = OriginalIdentity.Read(photo);
            var row = new JsonObject
            {
                ["identity"] = JsonNode.Parse(JsonSerializer.Serialize(identity)),
                ["state"] = new JsonObject
                {
                    ["settings"] = new JsonObject
                    {
                        ["exposure"] = 0.5,
                        ["opticalDiffusion"] = JsonNode.Parse(Diffusion.GetRawText()),
                        ["filmEmulsion"] = JsonNode.Parse(Emulsion.GetRawText())
                    }
                }
            };
            var edit = EditStore.ParseNativeEntryToSavedEdit(row.ToJsonString());
            Assert.NotNull(edit);
            Assert.Equal(OpticalDiffusionSettings.FromJson(Diffusion), OpticalDiffusionSettings.FromJson(edit!.Settings.OpticalDiffusion));
            Assert.Equal(FilmEmulsionSettings.FromJson(Emulsion), FilmEmulsionSettings.FromJson(edit.Settings.FilmEmulsion));
        }
        finally { Directory.Delete(root, true); }
    }
}
