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

    private static readonly string[] Blobs = ["eJxjcGj4L6AAAAaDAfA=", "eNrjEpHTMLIBAAI2ANM="];

    private static LocalMaskComponent Mask(string id, int blob) => new(LocalMaskComponentKind.Raster, id: id,
        raster: new LocalMaskRasterParams(3, 2, Blobs[blob], $"test/{blob}"));

    private static LocalMaskStackSettings TwoImageLayers() => new([
        new LocalMaskLayer(id: "subject", name: "Subject", components: [
            Mask("person", 0), Mask("dog", 1),
            new LocalMaskComponent(LocalMaskComponentKind.Brush, id: "stroke", brush: new LocalMaskBrushParams([new LocalMaskBrushStroke([new LocalMaskPoint(0.2, 0.3)])]))
        ], adjustments: new LocalMaskAdjustments(ExposureEv: 0.5, Contrast: 0.2, Highlights: -0.3)),
        new LocalMaskLayer(id: "sky", name: "Sky", components: [Mask("person", 1)], adjustments: new LocalMaskAdjustments(ExposureEv: -0.5))
    ]);

    private static JsonArray Listed()
    {
        var state = JsonSerializer.Serialize(AgentV25ParameterMapper.SnapshotState(new Adjustments { LocalMasks = TwoImageLayers() }, null, "a.dng", "w", true));
        Assert.All(Blobs, blob => Assert.DoesNotContain(blob.TrimEnd('='), state));
        return JsonNode.Parse(state)!["state_ui"]!["local.masks"]!["layers"]!.AsArray();
    }

    private static LocalMaskStackSettings Edit(Action<JsonArray> change, string mode = "diff")
    {
        var layers = Listed();
        change(layers);
        var settings = new Adjustments { LocalMasks = TwoImageLayers() };
        string? film = null;
        var changes = new Dictionary<string, object?> { ["mask_stack"] = JsonSerializer.SerializeToElement(layers), ["light.exposure"] = 0.25 };
        try { AgentV25ParameterMapper.ApplyChanges(changes, settings, ref film, mode: mode); }
        catch (AgentRpcException)
        {
            Assert.Equal(TwoImageLayers(), settings.LocalMasks);
            Assert.Equal(new Adjustments()[Parameter.Exposure], settings[Parameter.Exposure]);
            throw;
        }
        return settings.LocalMasks;
    }

    [Fact]
    public void AgentsEditImageMasksWithoutTheirData()
    {
        var original = TwoImageLayers();
        foreach (var mode in new[] { "diff", "absolute", "replace" }) Assert.Equal(original, Edit(_ => { }, mode));

        var added = Edit(layers => layers.Insert(0, JsonNode.Parse("""{"id":"haze","kind":"luminance_range","low":0.5,"adjustments":{"light.exposure":0.2}}""")));
        Assert.Equal(["haze", "subject", "sky"], added.Layers.Select(l => l.Id));
        Assert.Equal(original.Layers, added.Layers.Skip(1));

        var faded = Edit(layers => layers[0]!["components"]![0]!["opacity"] = 40);
        Assert.Equal(40, faded.Layers[0].Components[0].Opacity);
        Assert.Equal(original.Layers[0].Components.Select(c => c.Raster), faded.Layers[0].Components.Select(c => c.Raster));
        var brighter = Edit(layers => layers[0]!["adjustments"] = JsonNode.Parse("""{"light.exposure":1.25}"""));
        Assert.Equal(1.25, brighter.Layers[0].Adjustments.ExposureEv);
        Assert.Equal(original.Layers[0].Components.Select(c => c.Raster), brighter.Layers[0].Components.Select(c => c.Raster));

        var reordered = Edit(layers => { var first = layers[0]!; layers.RemoveAt(0); layers.Add(first); });
        Assert.Equal(original.Layers.Reverse(), reordered.Layers);
        Assert.Equal([original.Layers[1]], Edit(layers => layers.RemoveAt(0)).Layers);
        var emptied = Edit(layers => { layers[1]!["components"] = new JsonArray(); layers[1]!["adjustments"] = JsonNode.Parse("""{"light.exposure":0.3}"""); });
        Assert.Empty(emptied.Layers[1].Components);
        Assert.Equal(original.Layers[0], emptied.Layers[0]);
    }

    public static TheoryData<string, Action<JsonArray>> UnknownMasks => new()
    {
        { "layer id", layers => layers[0]!["id"] = "other" },
        { "no layer id", layers => layers[0]!.AsObject().Remove("id") },
        { "component id", layers => layers[1]!["components"]![0]!["id"] = "dog" },
        { "width", layers => layers[0]!["components"]![0]!["raster"]!["width"] = 2 },
        { "source", layers => layers[0]!["components"]![0]!["raster"]!["source"] = "test/1" },
        { "no component list", layers => layers[0]!.AsObject().Remove("components") },
        { "no kind", layers => { layers[0]!["components"]![0]!.AsObject().Remove("kind"); layers[0]!["components"]![0]!.AsObject().Remove("raster"); } },
        { "unknown kind", layers => layers[0]!["components"]![0]!["kind"] = "subject" }
    };

    [Theory]
    [MemberData(nameof(UnknownMasks))]
    public void AnImageMaskThatDoesNotMatchIsRefusedAndNothingChanges(string name, Action<JsonArray> change)
    {
        foreach (var mode in new[] { "diff", "replace" })
            Assert.Contains("Image mask not found", Assert.Throws<AgentRpcException>(() => { Edit(change, mode); }).Message + name);
    }

    [Fact]
    public void AnImageMaskPushedOutOfTheListIsRefusedAndReported()
    {
        var layers = Listed();
        for (var index = 0; index < LocalMaskLimits.MaxLayers; index++)
            layers.Insert(0, JsonNode.Parse("""{"kind":"radial","adjustments":{"light.exposure":0.1}}"""));
        var changes = AgentV25ParameterMapper.FillRasterData(new Dictionary<string, object?> { ["local.masks"] = layers }, TwoImageLayers());
        var report = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(changes, "diff", new Dictionary<string, object?>(), false);
        Assert.Equal(["local.masks"], report.ScrubbedFields);
    }

    [Fact]
    public async Task AssistantKeepsImageMasksAndReportsTheOnesItCannotMatch()
    {
        async Task<DarkroomAgentRunResult> Run(Action<JsonArray> change) =>
            await new DarkroomAgentOrchestrator(new EchoMasksClient(change), new MaskEnvironment())
                .RunAsync("darken the sky", AgentVlmProviderConfig.Default, null, zeroWritePreview: true);

        var added = await Run(layers => layers.Add(JsonNode.Parse("""{"id":"darker","kind":"linear","adjustments":{"light.exposure":-1}}""")));
        Assert.Equal(["subject", "sky", "darker"], added.FinalSettings.LocalMasks.Layers.Select(l => l.Id));
        Assert.Equal(TwoImageLayers().Layers, added.FinalSettings.LocalMasks.Layers.Take(2));
        Assert.DoesNotContain("local.masks", added.AllClampedOrScrubbedFields);

        var renamed = await Run(layers => layers[0]!["id"] = "other");
        Assert.Equal(TwoImageLayers(), renamed.FinalSettings.LocalMasks);
        Assert.Equal(["light.contrast"], renamed.NetDiff.Keys);
        Assert.Contains("local.masks", Assert.Single(renamed.Steps).ClampedOrScrubbedFields);
    }

    /// <summary>照着提示词里的蒙版列表返回修改，和真实模型一样看不到蒙版数据。</summary>
    private sealed class EchoMasksClient(Action<JsonArray> change) : IAgentVlmClient
    {
        public Task<AgentVlmPlannerResponse> PlanNextStepAsync(AgentVlmPlanRequest request, CancellationToken cancellationToken = default)
        {
            var layers = JsonSerializer.SerializeToNode(LocalMaskRasterParams.WithoutData(request.CurrentUiParams["local.masks"]))!["layers"]!.AsArray();
            change(layers);
            return Task.FromResult(new AgentVlmPlannerResponse("The sky is bright", new Dictionary<string, object?>
            {
                ["light.contrast"] = 3.0, ["local.masks"] = JsonSerializer.SerializeToElement(new { layers })
            }));
        }
    }

    private sealed class MaskEnvironment : IDarkroomEnvironmentAdapter
    {
        public Adjustments CaptureCurrentSettings() => new() { LocalMasks = TwoImageLayers() };
        public string? CaptureCurrentFilmId() => null;

        public Task<(byte[] JpegBytes, AgentScopesMetrics Scopes)> RenderAndDiagnoseAsync(
            Adjustments candidateSettings, string? candidateFilmId, IReadOnlyList<AgentRegionAnchor> anchors, CancellationToken cancellationToken) =>
            Task.FromResult((new byte[] { 0xFF, 0xD8, 0xFF, 0xD9 }, new AgentScopesMetrics(
                100, 100, 0.45, 0.1, 0.45, 0.9, 0.8, 0, 0, 0, 0, 20, 40, 1, 1, "balanced",
                [10, 20, 40, 20, 10], new AgentSkinAnchorMetrics(false, 0, 0, true), [], 5, 20, 50, 20, 5)));

        public Task<bool> CommitSettingsAsync(
            Adjustments targetSettings, string? targetFilmId, IReadOnlyDictionary<string, object?> netDiffChanges,
            string summaryLabel, CancellationToken cancellationToken) => Task.FromResult(true);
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
