using System.Text.Json;
using System.Text.Json.Nodes;
using RawLab.Windows; using RawLab.Windows.Agent;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class AgentRasterMaskTests
{
    internal static LocalMaskStackSettings Stack() => new([
        new LocalMaskLayer(id: "m", name: "Subject", components: [
            new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "c1",
                raster: new LocalMaskRasterParams(3, 2, "eJxjcGj4L6AAAAaDAfA=", "apple-vision/subject/1"))
        ])
    ]);

    internal static Adjustments Apply(object? masks)
    {
        var settings = new Adjustments { LocalMasks = Stack() };
        string? film = null;
        AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["local.masks"] = masks }, settings, ref film);
        return settings;
    }

    [Fact]
    public void AgentStateRoundTripKeepsRasterMasks()
    {
        var state = AgentV25ParameterMapper.SnapshotUIState(new Adjustments { LocalMasks = Stack() }, null)["local.masks"];
        Assert.Equal(Stack(), Apply(state).LocalMasks);

        // 简写形式（缺少 op 等必填字段）也必须带回同一块栅格。
        var shorthand = JsonNode.Parse(JsonSerializer.Serialize(state))!;
        shorthand["layers"]![0]!["components"]![0]!.AsObject().Remove("op");
        var component = Assert.Single(Assert.Single(Apply(JsonSerializer.SerializeToElement(shorthand)).LocalMasks.Layers).Components);
        Assert.Equal(Stack().Layers[0].Components[0].Raster, component.Raster);
    }

    [Fact]
    public void PromptCopyDropsOnlyTheDataAndCannotReplaceTheStoredMask()
    {
        var state = AgentV25ParameterMapper.SnapshotUIState(new Adjustments { LocalMasks = Stack() }, null)["local.masks"];
        var prompt = JsonSerializer.SerializeToElement(LocalMaskRasterParams.WithoutData(state));
        var raster = prompt.GetProperty("layers")[0].GetProperty("components")[0].GetProperty("raster");
        Assert.False(raster.TryGetProperty("data", out _));
        Assert.Equal(3, raster.GetProperty("width").GetInt32());

        Assert.False(AgentV25ParameterMapper.TryParseLocalMaskStack(prompt, out _));
        Assert.Equal(Stack(), Apply(prompt).LocalMasks);
        Assert.Null(LocalMaskRasterParams.WithoutData(null));
    }
}

[Trait("Category", "Native")]
[Trait("Suite", "default")]
public sealed class AgentRasterMaskNativeTests
{
    [Fact]
    public void MaskThatLutoolsCannotDecodeLeavesTheStoredMask()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be loadable to check mask data.");
        var state = JsonSerializer.Serialize(AgentV25ParameterMapper.SnapshotUIState(new Adjustments { LocalMasks = AgentRasterMaskTests.Stack() }, null)["local.masks"]);
        var damaged = state.Replace("DAfA=", "DAfE=");
        Assert.NotEqual(state, damaged);
        Assert.True(AgentV25ParameterMapper.TryParseLocalMaskStack(JsonDocument.Parse(state).RootElement, out _));
        Assert.False(AgentV25ParameterMapper.TryParseLocalMaskStack(JsonDocument.Parse(damaged).RootElement, out _));
        Assert.Equal(AgentRasterMaskTests.Stack(), AgentRasterMaskTests.Apply(JsonDocument.Parse(damaged).RootElement).LocalMasks);
    }
}
