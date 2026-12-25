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
        raster: new LocalMaskRasterParams(3, 2, Blobs[blob], $"test/{blob}", rect: blob == 0 ? new(0.1, 0.25, 0.7, 1) : null));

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
        Assert.Equal(0.2, brighter.Layers[0].Adjustments.Contrast, 4);
        Assert.Equal(-0.3, brighter.Layers[0].Adjustments.Highlights, 4);
        Assert.Equal(original.Layers[0].Components.Select(c => c.Raster), brighter.Layers[0].Components.Select(c => c.Raster));

        // 列出来的蒙版没有羽化时可以直接加上；不提羽化时保持原值。
        var soft = Edit(layers => layers[0]!["components"]![0]!["raster"]!["feather"] = 20);
        Assert.Equal(new LocalMaskRasterParams(3, 2, Blobs[0], "test/0", 20, new(0.1, 0.25, 0.7, 1)), soft.Layers[0].Components[0].Raster);
        Assert.Equal(original.Layers[1], soft.Layers[1]);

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
        { "rect", layers => layers[0]!["components"]![0]!["raster"]!["rect"] = JsonNode.Parse("[0.1,0.25,0.7,0.9]") },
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

    private const string Radial = """{"kind":"radial_gradient","op":"add","enabled":true,"inverted":false,"opacity":100,"radial":{"center":{"x":0.2,"y":0.3},"radius_x":0.1,"radius_y":0.1,"rotation_deg":0,"feather":50,"midpoint":50}}""";
    private const string Full = """{"id":"a","enabled":true,"inverted":false,"amount":100,"components":[""" + Radial + """],"adjustments":{"exposure_ev":0.5,"contrast":1,"highlights":1}}""";
    private const string Linear = """{"id":"s","kind":"linear","adjustments":{"light.exposure":0.3}}""";

    private static string Describe(IEnumerable<LocalMaskLayer> layers) => string.Join("; ", layers.Select(layer => FormattableString.Invariant(
        $"{layer.Id}/{layer.Name}[{string.Join(" ", layer.Components.Select(c => $"{c.Id}:{c.Kind}"))}] {layer.Adjustments.ExposureEv},{layer.Adjustments.Contrast},{layer.Adjustments.Highlights + 0.0}")));

    // 不涉及图像蒙版的修改，结果照抄自支持图像蒙版之前的版本。唯一的差别是现在每个图层和组件都有 id。
    [Theory]
    [InlineData("""[{"kind":"radial"},{"kind":"linear"}]""", "mask-1/Mask 1[mask-1-c1:RadialGradient] 0,0,0; mask-2/Mask 2[mask-2-c1:LinearGradient] 0,0,0")]
    [InlineData("[" + Full + "]", "a/[a-c1:RadialGradient] 0.5,1,1")]
    [InlineData("{\"layers\":[" + Full + "]}", "a/[a-c1:RadialGradient] 0.5,1,1")]
    [InlineData("[" + Full + "," + Linear + "]", "a/[a-c1:RadialGradient] 0.5,1,1; s/Mask 2[s:LinearGradient] 0.3,0,0")]
    [InlineData("""[{"components":[""" + Radial + "]}]", "mask-1/Mask 1[mask-1-c1:RadialGradient] 0,0,0")]
    [InlineData("""{"layers":[{"enabled":true,"inverted":false,"amount":100,"components":[""" + Radial + """],"adjustments":{}}]}""", "mask-1/[mask-1-c1:RadialGradient] 0,0,0")]
    [InlineData("""[{"id":"a","components":[],"center":{"x":0.2,"y":0.2},"adjustments":{"light.exposure":0.5}}]""", "a/Mask 1[a:RadialGradient] 0.5,0,0")]
    [InlineData("""[{"id":"a","components":[{"kind":"brush","op":"add","brush":{"strokes":[]}}]}]""", "a/Mask 1[a-c1:RadialGradient] 0,0,0")]
    [InlineData("""[{"id":"a","id":"b","kind":"radial"}]""", "b/Mask 1[b:RadialGradient] 0,0,0")]
    [InlineData("""[{"id":"a","kind":"subject"}]""", "a/Mask 1[a:RadialGradient] 0,0,0")]
    [InlineData("""[{"id":"mask-2","kind":"radial"},{"kind":"linear"},{"kind":"radial"}]""",
        "mask-2/Mask 1[mask-2:RadialGradient] 0,0,0; mask-4/Mask 2[mask-4-c1:LinearGradient] 0,0,0; mask-3/Mask 3[mask-3-c1:RadialGradient] 0,0,0")]
    [InlineData("""[{"components":[{"kind":"radial"},{"id":"mask-1-c1","kind":"linear"}]}]""", "mask-1/Mask 1[mask-1-c3:RadialGradient mask-1-c1:LinearGradient] 0,0,0")]
    [InlineData("[]", "")]
    [InlineData("null", "")]
    [InlineData("\"x\"", null)]
    public void EditsWithoutImageMasksStayAsTheyWere(string masks, string? stored)
    {
        var settings = new Adjustments();
        string? film = null;
        using var changes = JsonDocument.Parse("""{"masks":""" + masks + "}");
        var applied = AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?>
        {
            ["mask_stack"] = changes.RootElement.GetProperty("masks"), ["light.contrast"] = 2.0
        }, settings, ref film);
        Assert.Equal(stored == null ? ["light.contrast"] : ["local.masks", "light.contrast"], applied);
        Assert.Equal(stored ?? "", Describe(settings.LocalMasks.Layers));
    }

    [Fact]
    public void NewShapesNextToImageMasksKeepTheirValues()
    {
        var edited = Edit(layers =>
        {
            layers.Add(JsonNode.Parse(Full));
            layers.Add(JsonNode.Parse("""{"components":[],"center":{"x":0.2,"y":0.2},"adjustments":{"light.exposure":0.3}}"""));
        });
        Assert.Equal(TwoImageLayers().Layers, edited.Layers.Take(2));
        Assert.Equal("a/Mask 3[a-c1:RadialGradient] 0.5,1,1; mask-4/Mask 4[mask-4-c1:RadialGradient] 0.3,0,0", Describe(edited.Layers.Skip(2)));
        Assert.Throws<AgentRpcException>(() => Edit(layers => layers.Add(JsonNode.Parse("""{"id":"new","components":[{"id":"x"}]}"""))));
    }

    // 按 id 删除时只能少掉那一项，所以补的 id 不能和列表里任何一个相同，包括排在后面的。
    [Fact]
    public void NewLayersAndComponentsNextToImageMasksGetFreeIds()
    {
        var longId = new string('x', LocalMaskLimits.MaxIdUtf8Bytes);
        var head = longId[..^3];
        var settings = new Adjustments { LocalMasks = new([
            new LocalMaskLayer(id: "mask-2", components: [Mask("mask-2-c2", 0)]), new LocalMaskLayer(id: longId, components: [Mask("person", 1)])]) };
        var layers = JsonSerializer.SerializeToNode(LocalMaskRasterParams.WithoutData(
            AgentV25ParameterMapper.SnapshotUIState(settings, null)["local.masks"]))!["layers"]!.AsArray();
        layers[0]!["components"]!.AsArray().Add(JsonNode.Parse(Radial));
        layers[1]!["components"]!.AsArray().Add(JsonNode.Parse(Radial));
        layers[1]!["components"]!.AsArray().Add(JsonNode.Parse("""{"kind":"linear"}"""));
        layers.Insert(1, JsonNode.Parse("""{"kind":"radial"}"""));
        string? film = null;
        AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["mask_stack"] = JsonSerializer.SerializeToElement(layers) }, settings, ref film);
        Assert.Equal(["mask-2", "mask-4", longId], settings.LocalMasks.Layers.Select(l => l.Id));
        Assert.Equal(["mask-2-c2", "mask-2-c3", "mask-4-c1", "person", head + "-c2", head + "-c3"],
            settings.LocalMasks.Layers.SelectMany(l => l.Components).Select(c => c.Id));
        Assert.Equal(Blobs, settings.LocalMasks.Layers.SelectMany(l => l.Components).Where(c => c.Raster != null).Select(c => c.Raster!.Data));
    }

    [Theory]
    [InlineData("""{"id":"sky","kind":"radial"}""", -1)]
    [InlineData("""{"id":"person","kind":"radial"}""", 0)]
    public void TwoItemsWithOneIdNextToImageMasksAreRefused(string item, int layer) =>
        Assert.Contains("Give each one its own id", Assert.Throws<AgentRpcException>(() => Edit(layers =>
            (layer < 0 ? layers : layers[layer]!["components"]!.AsArray()).Add(JsonNode.Parse(item)))).Message);

    // 两份蒙版列表里有一份不能应用时，另一份会顶替图像蒙版；null 会清空它。两种都保持原样并报告。
    [Theory]
    [InlineData("""{"local_masks":"LISTED","masks":[{"id":"z","kind":"radial"}]}""")]
    [InlineData("""{"local_masks":"DAMAGED","masks":[{"id":"z","kind":"radial"}]}""")]
    [InlineData("""{"local_masks":[{"id":"z","kind":"radial"}],"masks":"LISTED"}""")]
    [InlineData("""{"local_masks":[{"id":"z","kind":"radial"}],"masks":null}""")]
    [InlineData("""{"local_masks":null}""")]
    public void TwoMaskListsOrNullLeaveImageMasksAndAreReported(string edit)
    {
        var listed = Listed().ToJsonString();
        using var json = JsonDocument.Parse(edit.Replace("\"LISTED\"", listed).Replace("\"DAMAGED\"", listed.Replace("\"width\"", "\"data\":\"AAAA\",\"width\"")));
        foreach (var mode in new[] { "diff", "replace" })
        foreach (var plainNull in new[] { false, true })
        {
            var changes = json.RootElement.EnumerateObject().ToDictionary(
                p => p.Name, p => plainNull && p.Value.ValueKind == JsonValueKind.Null ? null : (object?)p.Value);
            changes["light.contrast"] = 2.0;
            Assert.Equal(["light.contrast"], AgentV25ParameterMapper.ResolveImageMasks(changes, TwoImageLayers(), false, out var refused).Keys);
            Assert.True(refused);
            var settings = new Adjustments { LocalMasks = TwoImageLayers() };
            string? film = null;
            Assert.Equal(["light.contrast"], AgentV25ParameterMapper.ApplyChanges(changes, settings, ref film, mode: mode));
            Assert.Equal(TwoImageLayers(), settings.LocalMasks);
        }
    }

    [Theory]
    [InlineData("diff")]
    [InlineData("replace")]
    public void AnImageMaskEditThatCannotBeKeptLeavesTheMasksAndAppliesTheRest(string mode)
    {
        foreach (var hdr in new[] { false, true })
        {
            var layers = Listed();
            if (!hdr) layers[0]!["components"]![0]!["raster"]!["data"] = null;
            var settings = new Adjustments { LocalMasks = TwoImageLayers() };
            if (hdr) settings.HDR = new HDRSettings { Mode = HDRMode.Hdr };
            string? film = null;
            var applied = AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["local.masks"] = layers, ["light.contrast"] = 2.0 }, settings, ref film, mode: mode);
            Assert.Equal(["light.contrast"], applied);
            Assert.Equal(TwoImageLayers(), settings.LocalMasks);
        }
    }

    [Fact]
    public void AnImageMaskPushedOutOfTheListIsRefusedAndReported()
    {
        var layers = Listed();
        for (var index = 0; index < LocalMaskLimits.MaxLayers; index++)
            layers.Insert(0, JsonNode.Parse("""{"kind":"radial","adjustments":{"light.exposure":0.1}}"""));
        var changes = new Dictionary<string, object?> { ["local.masks"] = layers, ["light.exposure"] = 0.5 };
        Assert.Equal(["light.exposure"], AgentV25ParameterMapper.ResolveImageMasks(changes, TwoImageLayers(), false, out var refused).Keys);
        Assert.True(refused);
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

    [Fact]
    public async Task AssistantProposalSkipsStaleMasksAndKeepsPreviewMatchingApply()
    {
        var baseSettings = new Adjustments { LocalMasks = TwoImageLayers() };
        var result = await new DarkroomAgentOrchestrator(
                new EchoMasksClient(layers => layers.Add(JsonNode.Parse("""{"id":"darker","kind":"linear","adjustments":{"light.exposure":-1}}"""))),
                new MaskEnvironment())
            .RunAsync("darken the sky", AgentVlmProviderConfig.Default, null, zeroWritePreview: true);

        Assert.True(result.Succeeded);
        Assert.Equal(TwoImageLayers(), result.BaseMasks);
        Assert.True(result.NetDiff.ContainsKey("local.masks"));
        Assert.True(result.NetDiff.ContainsKey("light.contrast"));

        // 蒙版未改动时，预览与应用都保留提案里的蒙版修改。
        var unchanged = DarkroomAgentOrchestrator.ResolveProposal(result, baseSettings, null);
        Assert.False(unchanged.SkippedMasks);
        Assert.True(unchanged.DiffChanges.ContainsKey("local.masks"));
        Assert.Equal(["subject", "sky", "darker"], unchanged.PreviewSettings.LocalMasks.Layers.Select(l => l.Id));

        // 提案生成后用户修改了蒙版：跳过提案的蒙版部分、应用其余调整，且预览与应用结果完全一致。
        var userEdited = baseSettings.Capture().Restore();
        userEdited.LocalMasks = new LocalMaskStackSettings([
            new LocalMaskLayer(
                id: "subject",
                name: "Subject",
                components: TwoImageLayers().Layers[0].Components,
                adjustments: new LocalMaskAdjustments(ExposureEv: 1.1, Contrast: 0.2, Highlights: -0.3)),
            TwoImageLayers().Layers[1],
            new LocalMaskLayer(
                id: "user-added",
                name: "User Mask",
                components: [new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, id: "user-added-c1")],
                adjustments: new LocalMaskAdjustments(ExposureEv: 0.35))
        ]);

        var resolved = DarkroomAgentOrchestrator.ResolveProposal(result, userEdited, null);
        Assert.True(resolved.MasksChanged);
        Assert.True(resolved.SkippedMasks);
        Assert.False(resolved.DiffChanges.ContainsKey("local.masks"));
        Assert.True(resolved.DiffChanges.ContainsKey("light.contrast"));
        Assert.Equal(userEdited.LocalMasks, resolved.PreviewSettings.LocalMasks);

        var applied = userEdited.Capture().Restore();
        string? film = null;
        AgentV25ParameterMapper.ApplyChanges(
            resolved.DiffChanges, applied, ref film,
            mode: "diff", units: "ui", disambiguateDiffTargets: false);
        Assert.Equal(resolved.PreviewSettings.LocalMasks, applied.LocalMasks);
        Assert.Equal(resolved.PreviewSettings[Parameter.Contrast], applied[Parameter.Contrast], 4);
        Assert.Equal(userEdited.LocalMasks, applied.LocalMasks);

        // 直接应用模式下若规划期间用户改动了蒙版，同样跳过蒙版只提交其余修改。
        var liveMasks = TwoImageLayers();
        IReadOnlyDictionary<string, object?>? committedDiff = null;
        var directEnv = new MutableMaskEnvironment(
            () => new Adjustments { LocalMasks = liveMasks },
            diff => committedDiff = diff);
        var directClient = new EchoMasksClient(layers =>
        {
            layers.Add(JsonNode.Parse("""{"id":"darker","kind":"linear","adjustments":{"light.exposure":-1}}"""));
            liveMasks = userEdited.LocalMasks;
        });
        var direct = await new DarkroomAgentOrchestrator(directClient, directEnv)
            .RunAsync("darken the sky", AgentVlmProviderConfig.Default, null, zeroWritePreview: false);
        Assert.True(direct.Succeeded);
        Assert.True(direct.MasksSkippedBecauseChanged);
        Assert.NotNull(committedDiff);
        Assert.False(committedDiff!.ContainsKey("local.masks"));
        Assert.True(committedDiff.ContainsKey("light.contrast"));
        Assert.Equal(userEdited.LocalMasks, direct.FinalSettings.LocalMasks);
    }

    [Fact]
    public void ReplaceModeWithoutMaskOrGeometryPreservesUserWork()
    {
        var originalMasks = TwoImageLayers();
        var originalHeal = new SpotHealSettings([
            new SpotHealItem(id: "dust-1", radius: 0.02, target: new SpotHealPoint(0.4, 0.3))
        ]);
        var originalGeometry = new GeometrySettings(
            CropX: 0.1, CropY: 0.15, CropWidth: 0.75, CropHeight: 0.70,
            QuarterTurns: 1, FlipHorizontal: true, FlipVertical: false,
            StraightenDegrees: 4.5, PerspectiveHorizontal: 0.0, PerspectiveVertical: 0.0);
        var originalLens = new LensSettings(
            Distortion: true, Tca: true, AutoCrop: true, Manual: true,
            ProfileId: "test-lens", Vignetting: true, DefringePurpleAmount: 3.0);
        var settings = new Adjustments
        {
            LocalMasks = originalMasks,
            SpotHeal = originalHeal,
            Geometry = originalGeometry,
            Lens = originalLens,
            AIDenoiseEnabled = true,
            AIDenoiseStrength = 65.0
        };
        settings.Set(Parameter.Exposure, 1.2);
        settings.Set(Parameter.Contrast, 1.35);

        var jump = AgentV25ParameterMapper.CheckLargeJump(
            new Dictionary<string, object?> { ["light.exposure"] = 0.4 },
            mode: "replace",
            settings);
        Assert.False(jump.RequiresConfirmation);
        Assert.DoesNotContain("mask_stack_replace", jump.Reasons);

        string? film = null;
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["light.exposure"] = 0.4 },
            settings,
            ref film,
            mode: "replace",
            units: "ui");

        Assert.Equal(0.4, settings[Parameter.Exposure], 4);
        Assert.Equal(1.0, settings[Parameter.Contrast], 4);
        Assert.Equal(originalMasks, settings.LocalMasks);
        Assert.Equal(originalHeal, settings.SpotHeal);
        Assert.Equal(originalGeometry, settings.Geometry);
        Assert.Equal(originalLens, settings.Lens);
        Assert.True(settings.AIDenoiseEnabled);
        Assert.Equal(65.0, settings.AIDenoiseStrength, 4);

        // Explicitly naming a geometry field updates only that field while keeping the rest.
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["geometry.straighten_degrees"] = 2.0 },
            settings,
            ref film,
            mode: "replace",
            units: "ui");
        Assert.Equal(2.0, settings.Geometry.StraightenDegrees, 4);
        Assert.Equal(0.1, settings.Geometry.CropX, 4);
        Assert.Equal(1, settings.Geometry.QuarterTurns);
        Assert.Equal(originalMasks, settings.LocalMasks);
        Assert.Equal(originalHeal, settings.SpotHeal);
    }

    [Fact]
    public void ShorthandMaskAdjustmentsPreserveUnnamedSlidersAndToneCurve()
    {
        var customCurve = new ToneCurveShape(ToneCurveMode.Custom, [
            new ToneCurvePoint(0.0, 0.0), new ToneCurvePoint(0.5, 0.72), new ToneCurvePoint(1.0, 1.0)
        ]);
        var richAdj = new LocalMaskAdjustments(
            ExposureEv: 0.5, Contrast: 0.25, Highlights: -0.35, Shadows: 0.4,
            Saturation: 0.15, Clarity: 0.3, ToneCurve: customCurve);

        // 1. 含图像蒙版的图层用简写 adjustments 改曝光时，保留未点名滑块、色调曲线和图层元数据。
        var rasterSettings = new Adjustments
        {
            LocalMasks = new LocalMaskStackSettings([
                new LocalMaskLayer(
                    id: "subject", name: "My Subject", enabled: true, inverted: true, amount: 75,
                    components: [Mask("person", 0)], adjustments: richAdj)
            ])
        };
        string? film = null;
        var rasterEdit = JsonDocument.Parse("""[{"id":"subject","components":[{"id":"person","kind":"raster"}],"adjustments":{"light.exposure":1.25}}]""").RootElement;
        AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["local.masks"] = rasterEdit }, rasterSettings, ref film);
        var updatedRaster = Assert.Single(rasterSettings.LocalMasks.Layers);
        Assert.Equal(1.25, updatedRaster.Adjustments.ExposureEv, 4);
        Assert.Equal(0.25, updatedRaster.Adjustments.Contrast, 4);
        Assert.Equal(-0.35, updatedRaster.Adjustments.Highlights, 4);
        Assert.Equal(0.4, updatedRaster.Adjustments.Shadows, 4);
        Assert.Equal(0.15, updatedRaster.Adjustments.Saturation, 4);
        Assert.Equal(0.3, updatedRaster.Adjustments.Clarity, 4);
        Assert.Equal(customCurve, updatedRaster.Adjustments.ToneCurve);
        Assert.Equal("My Subject", updatedRaster.Name);
        Assert.True(updatedRaster.Inverted);
        Assert.Equal(75, updatedRaster.Amount, 4);

        // 2. 纯参数化蒙版图层用简写 adjustments 改曝光时，同样保留未点名滑块与色调曲线。
        var shapeSettings = new Adjustments
        {
            LocalMasks = new LocalMaskStackSettings([
                new LocalMaskLayer(
                    id: "sky", name: "Sky", enabled: true, inverted: false, amount: 85,
                    components: [new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: "grad")],
                    adjustments: richAdj)
            ])
        };
        var shapeEdit = JsonDocument.Parse("""[{"id":"sky","components":[{"id":"grad","kind":"linear_gradient"}],"adjustments":{"light.exposure":-0.75}}]""").RootElement;
        AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["local.masks"] = shapeEdit }, shapeSettings, ref film);
        var updatedShape = Assert.Single(shapeSettings.LocalMasks.Layers);
        Assert.Equal(-0.75, updatedShape.Adjustments.ExposureEv, 4);
        Assert.Equal(0.25, updatedShape.Adjustments.Contrast, 4);
        Assert.Equal(customCurve, updatedShape.Adjustments.ToneCurve);
        Assert.Equal("Sky", updatedShape.Name);
        Assert.Equal(85, updatedShape.Amount, 4);
    }

    [Fact]
    public async Task ImageMaskRefusalsAreLocalizedInUiAndEnglishInProtocol()
    {
        // 1. 未知图像蒙版：对外异常 Message 保持英文，界面 UserFacingMessage 与暗房助手步骤提示走 Shared/strings 本地化。
        var exNotFound = Assert.Throws<AgentRpcException>(() => Edit(layers => layers[0]!["id"] = "other"));
        Assert.Contains("Image mask not found", exNotFound.Message);
        Assert.Equal(Loc.Text("找不到对应的图像蒙版，已保留当前照片中的蒙版。"), exNotFound.UserFacingMessage);

        // 2. 重复编号：对外保持英文，界面本地化。
        var exDup = Assert.Throws<AgentRpcException>(() => Edit(layers => layers.Add(JsonNode.Parse("""{"id":"sky","kind":"radial"}"""))));
        Assert.Contains("Give each one its own id", exDup.Message);
        Assert.Equal(Loc.Text("存在重复的蒙版图层或组件编号，已保留当前照片中的蒙版。"), exDup.UserFacingMessage);

        // 3. 软拒绝（HDR、多份列表、无效/超限）：返回本地化 UI 原因。
        var listed = Listed();
        _ = AgentV25ParameterMapper.ResolveImageMasks(
            new Dictionary<string, object?> { ["local.masks"] = listed }, TwoImageLayers(), isHdr: true, out var hdrRefused, out var hdrUi);
        Assert.True(hdrRefused);
        Assert.Equal(Loc.Text("HDR 模式下无法编辑图像蒙版。"), hdrUi);

        _ = AgentV25ParameterMapper.ResolveImageMasks(
            new Dictionary<string, object?> { ["local.masks"] = listed, ["masks"] = JsonNode.Parse("""[{"id":"z","kind":"radial"}]""") },
            TwoImageLayers(), isHdr: false, out var multiRefused, out var multiUi);
        Assert.True(multiRefused);
        Assert.Equal(Loc.Text("已保留原有图像蒙版：本次修改包含多份蒙版列表。"), multiUi);

        _ = AgentV25ParameterMapper.ResolveImageMasks(
            new Dictionary<string, object?> { ["local.masks"] = null }, TwoImageLayers(), isHdr: false, out var badRefused, out var badUi);
        Assert.True(badRefused);
        Assert.Equal(Loc.Text("已保留原有图像蒙版：蒙版列表无效或超出上限。"), badUi);

        // 4. 暗房助手拒绝未知图像蒙版时，步骤记录带有本地化原因。
        var renamed = await new DarkroomAgentOrchestrator(
                new EchoMasksClient(layers => layers[0]!["id"] = "other"), new MaskEnvironment())
            .RunAsync("darken the sky", AgentVlmProviderConfig.Default, null, zeroWritePreview: true);
        Assert.Equal(Loc.Text("找不到对应的图像蒙版，已保留当前照片中的蒙版。"), Assert.Single(renamed.Steps).MaskRefusalNotice);
    }

    [Fact]
    public void WholePhotoImageMaskRectMatchesCoreStoreContract()
    {
        // 与核心存储保持一致：带 data 写入全图 rect=[0,0,1,1] 时规范化省略 rect；无 data 匹配时发送 rect=[0,0,1,1] 必须拒绝。
        var wholeWithRect = JsonDocument.Parse(
            """[{"id":"subject","components":[{"id":"dog","kind":"raster","op":"add","raster":{"width":3,"height":2,"encoding":"zlib-r8","data":"eNrjEpHTMLIBAAI2ANM=","source":"test/1","rect":[0,0,1,1]}}]}]"""
        ).RootElement;
        var settings = new Adjustments();
        string? film = null;
        AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["local.masks"] = wholeWithRect }, settings, ref film);
        var stateJson = JsonSerializer.SerializeToElement(
            AgentV25ParameterMapper.SnapshotUIState(settings, null)["local.masks"]);
        var storedRaster = stateJson.GetProperty("layers")[0].GetProperty("components")[0].GetProperty("raster");
        Assert.False(storedRaster.TryGetProperty("rect", out _));

        var ex = Assert.Throws<AgentRpcException>(() =>
            Edit(layers => layers[0]!["components"]![1]!["raster"]!["rect"] = JsonNode.Parse("[0,0,1,1]")));
        Assert.Contains("Image mask not found", ex.Message);
    }

    [Fact]
    public void Rev2ShorthandPreservesBrushCanonicalSlidersAndOmittedComponents()
    {
        var customCurve = new ToneCurveShape(ToneCurveMode.Custom, [
            new ToneCurvePoint(0.0, 0.0), new ToneCurvePoint(0.5, 0.72), new ToneCurvePoint(1.0, 1.0)
        ]);
        var brushComp = new LocalMaskComponent(
            LocalMaskComponentKind.Brush,
            id: "b1",
            brush: new LocalMaskBrushParams([
                new LocalMaskBrushStroke([new LocalMaskPoint(0.2, 0.3), new LocalMaskPoint(0.4, 0.5)], 0.05),
                new LocalMaskBrushStroke([new LocalMaskPoint(0.6, 0.7)], 0.08)
            ]));
        var brushLayer = new LocalMaskLayer(
            id: "face", name: "Face", enabled: true, inverted: false, amount: 80,
            components: [brushComp],
            adjustments: new LocalMaskAdjustments(ExposureEv: 0.4, Contrast: 0.25, Highlights: -0.35, Shadows: 0.4, ToneCurve: customCurve));

        static JsonArray Listed(Adjustments s) =>
            JsonSerializer.SerializeToNode(AgentV25ParameterMapper.SnapshotUIState(s, null)["local.masks"])!["layers"]!.AsArray();

        // Finding 1A: 无图像蒙版时，简写改画笔层曝光必须保留手绘画笔笔触、未点名滑块与曲线。
        var settings = new Adjustments { LocalMasks = new LocalMaskStackSettings([brushLayer]) };
        string? film = null;
        var edit1A = Listed(settings);
        edit1A[0]!["adjustments"] = JsonNode.Parse("""{"light.exposure":-0.5}""");
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(edit1A) },
            settings, ref film, mode: "diff", units: "ui");
        Assert.Equal([brushComp], settings.LocalMasks.Layers[0].Components);
        Assert.Equal(-0.5, settings.LocalMasks.Layers[0].Adjustments.ExposureEv, 4);
        Assert.Equal(0.4, settings.LocalMasks.Layers[0].Adjustments.Shadows, 4);
        Assert.Equal(customCurve, settings.LocalMasks.Layers[0].Adjustments.ToneCurve);

        // Finding 1B: 旁路追加简写图层时，未动的手绘画笔层与规范滑块不得退化、缩小 100 倍或翻转高光符号。
        settings = new Adjustments { LocalMasks = new LocalMaskStackSettings([brushLayer]) };
        var edit1B = Listed(settings);
        edit1B.Add(JsonNode.Parse("""{"id":"sky","kind":"linear","adjustments":{"light.exposure":-1.0}}"""));
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(edit1B) },
            settings, ref film, mode: "diff", units: "ui");
        Assert.Equal(2, settings.LocalMasks.Layers.Count);
        Assert.Equal(brushLayer, settings.LocalMasks.Layers[0]);

        // Finding 2 (Probes 1-3): 省略 components 以及未加前缀的 shadows=30 / temperature=25 均保留组件、滑块、曲线与元数据。
        var linearComp = new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: "grad");
        var skyLayer = new LocalMaskLayer(
            id: "sky", name: "Sky", enabled: true, inverted: false, amount: 85,
            components: [linearComp],
            adjustments: new LocalMaskAdjustments(ExposureEv: 0.5, Contrast: 0.25, Shadows: 0.4, ToneCurve: customCurve));

        foreach (var (payload, expExp, expShadows, expTemp) in new (string, double, double, double)[]
        {
            ("""[{"id":"sky","adjustments":{"light.exposure":-0.75}}]""", -0.75, 0.4, 0.0),
            ("""[{"id":"sky","adjustments":{"shadows":30}}]""", 0.5, 0.30, 0.0),
            ("""[{"id":"sky","adjustments":{"temperature":25}}]""", 0.5, 0.4, 25.0),
            ("""[{"id":"sky","components":[{"id":"grad","kind":"linear_gradient"}],"adjustments":{"temperature":25}}]""", 0.5, 0.4, 25.0),
        })
        {
            var st = new Adjustments { LocalMasks = new LocalMaskStackSettings([skyLayer]) };
            using var doc = JsonDocument.Parse(payload);
            AgentV25ParameterMapper.ApplyChanges(
                new Dictionary<string, object?> { ["local.masks"] = doc.RootElement.Clone() },
                st, ref film, mode: "diff", units: "ui");
            var layer = st.LocalMasks.Layers[0];
            Assert.Equal([linearComp], layer.Components);
            Assert.Equal(expExp, layer.Adjustments.ExposureEv, 4);
            Assert.Equal(0.25, layer.Adjustments.Contrast, 4);
            Assert.Equal(expShadows, layer.Adjustments.Shadows, 4);
            Assert.Equal(expTemp, layer.Adjustments.Temperature, 4);
            Assert.Equal(customCurve, layer.Adjustments.ToneCurve);
            Assert.Equal("Sky", layer.Name);
            Assert.Equal(85.0, layer.Amount, 4);
        }
    }

    [Fact]
    public void Rev4cProposalCacheDotPercentAndIntClamp()
    {
        // No. 17: 带点号简写名始终按百分制解析（含 -1..1），纯名允许 -1..1，light.exposure 保持 EV。
        var pctSettings = new Adjustments();
        string? film = null;
        using (var doc = JsonDocument.Parse("""
            [{"id":"m1","kind":"linear","adjustments":{
                "light.exposure":0.5,
                "light.contrast":1,
                "light.highlights":1,
                "light.shadows":-0.5,
                "effects.clarity":0.5
            }}]
            """))
        {
            AgentV25ParameterMapper.ApplyChanges(
                new Dictionary<string, object?> { ["local.masks"] = doc.RootElement.Clone() },
                pctSettings, ref film, mode: "diff", units: "ui");
        }
        var dotAdj = pctSettings.LocalMasks.Layers[0].Adjustments;
        Assert.Equal(0.5, dotAdj.ExposureEv, 6);
        Assert.Equal(0.01, dotAdj.Contrast, 6);
        Assert.Equal(-0.01, dotAdj.Highlights, 6);
        Assert.Equal(-0.005, dotAdj.Shadows, 6);
        Assert.Equal(0.005, dotAdj.Clarity, 6);

        var plainSettings = new Adjustments();
        using (var doc = JsonDocument.Parse("""[{"id":"m2","kind":"linear","adjustments":{"contrast":0.5,"highlights":1}}]"""))
        {
            AgentV25ParameterMapper.ApplyChanges(
                new Dictionary<string, object?> { ["local.masks"] = doc.RootElement.Clone() },
                plainSettings, ref film, mode: "diff", units: "ui");
        }
        Assert.Equal(0.5, plainSettings.LocalMasks.Layers[0].Adjustments.Contrast, 6);
        Assert.Equal(1.0, plainSettings.LocalMasks.Layers[0].Adjustments.Highlights, 6);

        // No. 22: 超大数字在整数转换前限幅/取模，不得溢出崩溃。
        var hugeSettings = new Adjustments();
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["geometry.quarter_turns"] = 1e30 },
            hugeSettings, ref film, mode: "absolute", units: "ui");
        Assert.InRange(hugeSettings.Geometry.QuarterTurns, 0, 3);
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["geometry.quarter_turns"] = -1e30 },
            hugeSettings, ref film, mode: "absolute", units: "ui");
        Assert.InRange(hugeSettings.Geometry.QuarterTurns, 0, 3);

        // No. 7: DarkroomProposalResolutionCache 相同状态只解析一次，滑块变化时不重复解码未变图像蒙版。
        var baseMasks = TwoImageLayers();
        var liveSettings = new Adjustments { LocalMasks = baseMasks.Copy() };
        var listed = JsonSerializer.SerializeToNode(LocalMaskRasterParams.WithoutData(
            AgentV25ParameterMapper.SnapshotUIState(liveSettings, null)["local.masks"]))!["layers"]!.AsArray();
        listed.Add(JsonNode.Parse("""{"id":"sky-new","kind":"linear","adjustments":{"light.exposure":-1.0}}"""));
        var proposal = new DarkroomAgentRunResult(
            Succeeded: true,
            ZeroWritePreview: true,
            CancelledByUser: false,
            FailureReason: null,
            Steps: [],
            FinalUiState: new Dictionary<string, object?>(),
            NetDiff: new Dictionary<string, object?>
            {
                ["light.exposure"] = 0.4,
                ["local.masks"] = JsonSerializer.SerializeToElement(new { layers = listed })
            },
            AllClampedOrScrubbedFields: [],
            PreservedExistingMasks: false,
            FinalSettings: liveSettings.Capture().Restore(),
            FinalFilmId: null,
            BaseMasks: baseMasks.Copy());

        var cache = new DarkroomProposalResolutionCache();
        for (var i = 0; i < 10; i++)
            _ = DarkroomAgentOrchestrator.ResolveProposal(proposal, liveSettings, null, cache: cache);
        Assert.Equal(1, cache.ResolutionCount);
        Assert.Equal(1, cache.MaskDecodeCount);

        for (var step = 1; step <= 5; step++)
        {
            liveSettings.Set(Parameter.Contrast, 1.0 + step * 0.05);
            _ = DarkroomAgentOrchestrator.ResolveProposal(proposal, liveSettings, null, cache: cache);
            _ = DarkroomAgentOrchestrator.ResolveProposal(proposal, liveSettings, null, cache: cache);
        }
        Assert.Equal(6, cache.ResolutionCount);
        Assert.Equal(1, cache.MaskDecodeCount);
    }

    [Fact]
    public void HdrToggleDuringProposalDoesNotPoisonMaskCache()
    {
        // Point 6: 助手运行/预览期间切开 HDR、结束后切回 SDR 时，绝不可缓存 HDR 下忽略蒙版得到的旧蒙版。
        var baseMasks = TwoImageLayers();
        var sdrBase = new Adjustments { LocalMasks = baseMasks.Copy() };
        var listed = JsonSerializer.SerializeToNode(LocalMaskRasterParams.WithoutData(
            AgentV25ParameterMapper.SnapshotUIState(sdrBase, null)["local.masks"]))!["layers"]!.AsArray();
        listed.Add(JsonNode.Parse("""{"id":"sky-hdr-toggle","kind":"linear","adjustments":{"light.exposure":-1.0}}"""));
        var proposal = new DarkroomAgentRunResult(
            Succeeded: true,
            ZeroWritePreview: true,
            CancelledByUser: false,
            FailureReason: null,
            Steps: [],
            FinalUiState: new Dictionary<string, object?>(),
            NetDiff: new Dictionary<string, object?>
            {
                ["light.exposure"] = 0.5,
                ["local.masks"] = JsonSerializer.SerializeToElement(new { layers = listed })
            },
            AllClampedOrScrubbedFields: [],
            PreservedExistingMasks: false,
            FinalSettings: sdrBase.Capture().Restore(),
            FinalFilmId: null,
            BaseMasks: baseMasks.Copy());

        var cache = new DarkroomProposalResolutionCache();

        // 1. 先在 HDR 开启状态下解析提案（HDR 拒绝蒙版，不应写入蒙版缓存）。
        var hdrSettings = new Adjustments
        {
            LocalMasks = baseMasks.Copy(),
            HDR = new HDRSettings { Mode = HDRMode.Hdr }
        };
        var hdrResolved = DarkroomAgentOrchestrator.ResolveProposal(proposal, hdrSettings, null, cache: cache);
        Assert.Equal(baseMasks, hdrResolved.PreviewSettings.LocalMasks);
        Assert.Equal(0, cache.MaskDecodeCount);

        // 2. 再切回 SDR：预览必须解码并显示提案新蒙版，且与 Apply 写入结果一致。
        var sdrLive = new Adjustments { LocalMasks = baseMasks.Copy() };
        var sdrResolved = DarkroomAgentOrchestrator.ResolveProposal(proposal, sdrLive, null, cache: cache);
        var applied = sdrLive.Capture().Restore();
        string? appliedFilm = null;
        AgentV25ParameterMapper.ApplyChanges(
            sdrResolved.DiffChanges, applied, ref appliedFilm,
            mode: "diff", units: "ui", disambiguateDiffTargets: false);

        Assert.Equal(3, sdrResolved.PreviewSettings.LocalMasks.Layers.Count);
        Assert.Contains(sdrResolved.PreviewSettings.LocalMasks.Layers, l => l.Id == "sky-hdr-toggle");
        Assert.Equal(applied.LocalMasks, sdrResolved.PreviewSettings.LocalMasks);
        Assert.Equal(1, cache.MaskDecodeCount);
    }

    [Fact]
    public async Task ApplyInlineHdrLookDuringProposalPreviewUpdatesStoredSettings()
    {
        // Point 7: 提案预览开启期间点击内联 HDR Look，读写必须针对底层 stored settings 而非预览拷贝。
        var storedSettings = new Adjustments
        {
            HDR = new HDRSettings { Mode = HDRMode.Hdr, Exposure = 0.0 }
        };
        var previewSettings = new Adjustments
        {
            HDR = new HDRSettings { Mode = HDRMode.Hdr, Exposure = 0.8 }
        };
        var expectedLook = new HDRLookSettings(
            Sha256: new string('a', 64),
            Name: "Test HDR Silver",
            Strength: 1.0);
        HDRSettings? loadInput = null;
        var markedEdited = false;
        var aiJob = new AIDenoiseJob((_, _, _) => { });
        var aiDiag = new AIDiagnosticStore(System.IO.Path.Combine(System.IO.Path.GetTempPath(), "rawlab-4d-win-diag"));

        var host = new PreviewRenderCoordinator.Host(
            GetFile: () => "photo.dng",
            GetLut: () => null,
            GetSettings: () => previewSettings,
            GetOpenRevision: () => 1,
            GetEditRevision: () => 1,
            IsReady: () => false,
            IsSyncing: () => false,
            SetSyncing: _ => { },
            IsInteracting: () => false,
            IsClosing: () => false,
            IsExporting: () => false,
            IsTransformActive: () => false,
            GetTransformGeneration: () => 0,
            GetTransformTool: () => TransformTool.Geometry,
            IsPreviewResizeEnabled: () => false,
            StopPreviewResize: () => { },
            StartPreviewResize: () => { },
            GetExactReady: () => true,
            SetExactReady: _ => { },
            GetRenderFailed: () => false,
            SetRenderFailed: _ => { },
            GetAutoExposing: () => false,
            SetAutoExposing: _ => { },
            GetAppPaths: () => AppPaths.Default,
            GetAiDiagnostics: () => aiDiag,
            GetAiPreference: () => new AIGpuPreference(),
            GetAiJob: () => aiJob,
            GetRequestedGpuMode: () => 0,
            GetRequestedAIBackend: () => 0,
            ResolveAIModelDirectory: () => null,
            IsAIResultReady: () => true,
            ReconcileAI: () => { },
            HandleAIFailure: _ => false,
            GetPreviewGeometry: () => new GeometrySettings(),
            GetPreviewLens: () => new LensSettings(),
            SetTransformPreviewReady: _ => { },
            SetGeometryCanvasSize: (_, _) => { },
            RefreshCropDraft: () => { },
            GetHslAccepted: () => (null, null, default),
            SetHslAccepted: (_, _, _) => { },
            SetSourceNativeSize: _ => { },
            CacheCurrentPhotoPreview: _ => { },
            SetAcceptedPhotoPreviewResources: _ => { },
            GetViewportSourceWidth: () => 0,
            SetViewportSourceSize: (_, _) => { },
            GetCanvasPreviewLongEdge: () => 2000,
            GetIsReferenceCurrent: () => false,
            IsInspectionNeedsReference: () => false,
            RefreshViewingFrames: () => { },
            RefreshRenderLabels: () => { },
            RefreshControls: () => { },
            UpdateBusy: () => { },
            Report: _ => { },
            SetStatus: (_, _) => { },
            RenderScheduled: () => { },
            DeliverRenderNotices: (_, _, _, fallback) => fallback,
            AfterRenderFailure: () => { },
            ClearPendingAllReset: () => { },
            QueuePendingReset: () => { },
            CancelProcessingMigration: () => { },
            TryFinishPendingProcessingMigration: () => { },
            RefreshOpenViewSourceAsync: (_, _, _) => { },
            RecordPhotoImport: _ => { },
            RecordExactPreviewBreadcrumb: _ => { },
            RecordPreviewError: _ => { },
            ClearAiNotReady: () => { },
            CancelCanvasProbeInputs: () => { },
            FinishClose: () => { },
            DispatchUi: a => a(),
            AcceptProbeResult: (_, _, _) => { },
            AcceptWbProbeResult: (_, _, _) => { },
            MarkEdited: () => markedEdited = true,
            PrepareAdjustmentCommand: () => true);

        using var coordinator = new PreviewRenderCoordinator();
        await coordinator.ApplyInlineHDRLookAsync(hdr =>
        {
            loadInput = hdr;
            return hdr.WithLook(expectedLook);
        }, host, () => storedSettings);

        Assert.True(markedEdited);
        Assert.NotNull(loadInput);
        Assert.Equal(0.0, loadInput!.Exposure, 6);
        Assert.Equal(expectedLook, storedSettings.HDR!.Look);
        Assert.Equal(0.0, storedSettings.HDR!.Exposure, 6);
        Assert.Null(previewSettings.HDR!.Look);
        Assert.Equal(0.8, previewSettings.HDR!.Exposure, 6);

        // 加载期间底层 stored 退出 HDR 时（即便预览拷贝仍处于 HDR），不得把新外观写回底层。
        markedEdited = false;
        var secondLook = new HDRLookSettings(
            Sha256: new string('b', 64),
            Name: "Should Not Write After Leaving HDR",
            Strength: 0.75);
        coordinator.InlineHdrLookPrepared = () =>
        {
            storedSettings.HDR = storedSettings.HDR! with { Mode = HDRMode.Sdr };
            return Task.CompletedTask;
        };
        await coordinator.ApplyInlineHDRLookAsync(hdr => hdr.WithLook(secondLook), host, () => storedSettings);
        Assert.False(markedEdited);
        Assert.Equal(HDRMode.Sdr, storedSettings.HDR!.Mode);
        Assert.Equal(expectedLook, storedSettings.HDR!.Look);
        Assert.Null(previewSettings.HDR!.Look);
    }

    [Fact]
    public void RandomInterleavedAgentAndUserEditsPreserveEveryUnnamedMaskAndSlider()
    {
        var rng = new Random(0x5241574C);
        var curveA = new ToneCurveShape(ToneCurveMode.Custom, [
            new ToneCurvePoint(0.0, 0.0), new ToneCurvePoint(0.5, 0.72), new ToneCurvePoint(1.0, 1.0)
        ]);
        var curveB = new ToneCurveShape(ToneCurveMode.Custom, [
            new ToneCurvePoint(0.0, 0.0), new ToneCurvePoint(0.45, 0.32), new ToneCurvePoint(1.0, 1.0)
        ]);
        var settings = new Adjustments
        {
            LocalMasks = new LocalMaskStackSettings([
                new LocalMaskLayer(
                    id: "subject", name: "Subject", enabled: true, inverted: false, amount: 80,
                    components: [Mask("person", 0), Mask("dog", 1)],
                    adjustments: new LocalMaskAdjustments(ExposureEv: 0.5, Contrast: 0.25, Highlights: -0.3, Shadows: 0.35, Clarity: 0.2, ToneCurve: curveA)),
                new LocalMaskLayer(
                    id: "sky", name: "Sky", enabled: true, inverted: false, amount: 90,
                    components: [new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: "grad")],
                    adjustments: new LocalMaskAdjustments(ExposureEv: -0.4, Contrast: 0.15, Saturation: -0.1, ToneCurve: curveB))
            ]),
            SpotHeal = new SpotHealSettings([new SpotHealItem(id: "dust-1", radius: 0.02, target: new SpotHealPoint(0.4, 0.3))]),
            Geometry = new GeometrySettings(0.1, 0.1, 0.8, 0.8, 1, false, false, 3.0, 0.0, 0.0),
            Lens = new LensSettings(Distortion: true, Tca: true, AutoCrop: true, Manual: true, ProfileId: "test-lens", Vignetting: true, DefringePurpleAmount: 2.0)
        };
        settings.Set(Parameter.Exposure, 0.2);
        settings.Set(Parameter.Contrast, 1.15);
        settings.Set(Parameter.Saturation, 1.1);

        string? film = null;
        string[] modes = ["diff", "absolute", "replace"];

        static JsonArray ListedLayers(Adjustments s)
        {
            var raw = LocalMaskRasterParams.WithoutData(AgentV25ParameterMapper.SnapshotUIState(s, null)["local.masks"]);
            return JsonSerializer.SerializeToNode(raw)!["layers"]!.AsArray();
        }

        double Signed(double maxAbs) => Math.Round((rng.NextDouble() * 2.0 - 1.0) * maxAbs, 2);

        // Phase 1 (120 步，无图像蒙版)：覆盖画笔 + 线性渐变栈，检验 non-raster 路径不把画笔退化为径向渐变且不缩小规范滑块。
        var brushComp = new LocalMaskComponent(
            LocalMaskComponentKind.Brush,
            id: "stroke-1",
            brush: new LocalMaskBrushParams([
                new LocalMaskBrushStroke([new LocalMaskPoint(0.25, 0.35), new LocalMaskPoint(0.45, 0.55)], 0.06)
            ]));
        var nonRaster = new Adjustments
        {
            LocalMasks = new LocalMaskStackSettings([
                new LocalMaskLayer("face", "Face", true, false, 85, [brushComp],
                    new LocalMaskAdjustments(ExposureEv: 0.3, Contrast: 0.2, Highlights: -0.25, Shadows: 0.35, ToneCurve: curveA)),
                new LocalMaskLayer("sky", "Sky", true, false, 90,
                    [new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: "grad")],
                    new LocalMaskAdjustments(ExposureEv: -0.3, Contrast: 0.1, ToneCurve: curveB))
            ]),
            SpotHeal = settings.SpotHeal,
            Geometry = settings.Geometry
        };
        nonRaster.Set(Parameter.Exposure, 0.1);
        nonRaster.Set(Parameter.Contrast, 0.1);

        for (var step = 0; step < 120; step++)
        {
            if (step % 4 == 0)
            {
                var cur = nonRaster.LocalMasks.Layers.ToList();
                var idx = rng.Next(cur.Count);
                cur[idx] = rng.Next(2) == 0
                    ? cur[idx].With(adjustments: cur[idx].Adjustments with { Shadows = Signed(0.6) })
                    : cur[idx].With(inverted: !cur[idx].Inverted);
                nonRaster.LocalMasks = new LocalMaskStackSettings(cur);
            }
            var before = nonRaster.Capture().Restore();
            var mode = modes[rng.Next(modes.Length)];
            var action = rng.Next(5);
            if (action == 0)
            {
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["light.exposure"] = Signed(0.8) },
                    nonRaster, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks, nonRaster.LocalMasks);
                Assert.Equal(before.SpotHeal, nonRaster.SpotHeal);
                Assert.Equal(before.Geometry, nonRaster.Geometry);
            }
            else if (action == 1)
            {
                var layers = ListedLayers(before);
                var targetIdx = rng.Next(layers.Count);
                var expected = before.LocalMasks.Layers.ToList();
                var keyKind = rng.Next(3);
                if (keyKind == 0)
                {
                    var v = Signed(1.5);
                    layers[targetIdx]!["adjustments"] = JsonNode.Parse(FormattableString.Invariant($$"""{"light.exposure":{{v}}}"""));
                    expected[targetIdx] = expected[targetIdx].With(adjustments: expected[targetIdx].Adjustments with { ExposureEv = v });
                }
                else if (keyKind == 1)
                {
                    var pct = (rng.Next(61) + 20) * (rng.Next(2) == 0 ? 1 : -1);
                    layers[targetIdx]!["adjustments"] = JsonNode.Parse(FormattableString.Invariant($$"""{"shadows":{{pct}}}"""));
                    expected[targetIdx] = expected[targetIdx].With(adjustments: expected[targetIdx].Adjustments with { Shadows = pct / 100.0 });
                }
                else
                {
                    var temp = rng.Next(81) - 40;
                    layers[targetIdx]!["adjustments"] = JsonNode.Parse(FormattableString.Invariant($$"""{"temperature":{{temp}}}"""));
                    layers[targetIdx]!.AsObject().Remove("enabled");
                    layers[targetIdx]!.AsObject().Remove("inverted");
                    layers[targetIdx]!.AsObject().Remove("amount");
                    expected[targetIdx] = expected[targetIdx].With(adjustments: expected[targetIdx].Adjustments with { Temperature = temp });
                }
                if (rng.Next(2) == 0) layers[targetIdx]!.AsObject().Remove("components");
                if (rng.Next(2) == 0) layers[targetIdx]!.AsObject().Remove("name");
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(layers) },
                    nonRaster, ref film, mode: mode, units: "ui");
                Assert.Equal(new LocalMaskStackSettings(expected), nonRaster.LocalMasks);
            }
            else if (action == 2)
            {
                var layers = ListedLayers(before);
                layers.Add(JsonNode.Parse("""{"kind":"linear","adjustments":{"light.exposure":-0.5}}"""));
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(layers) },
                    nonRaster, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks.Layers, nonRaster.LocalMasks.Layers.Take(before.LocalMasks.Layers.Count));
                var trimmed = ListedLayers(nonRaster);
                trimmed.RemoveAt(trimmed.Count - 1);
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(trimmed) },
                    nonRaster, ref film, mode: "diff", units: "ui");
                Assert.Equal(before.LocalMasks, nonRaster.LocalMasks);
            }
            else if (action == 3)
            {
                var layers = ListedLayers(before);
                var expected = before.LocalMasks.Layers.ToList();
                var first = layers[0]!; layers.RemoveAt(0); layers.Add(first);
                var firstExp = expected[0]; expected.RemoveAt(0); expected.Add(firstExp);
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(layers) },
                    nonRaster, ref film, mode: mode, units: "ui");
                Assert.Equal(new LocalMaskStackSettings(expected), nonRaster.LocalMasks);
            }
            else
            {
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["geometry.straighten_degrees"] = Signed(8.0) },
                    nonRaster, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks, nonRaster.LocalMasks);
            }
        }

        // Phase 2 (240 步，含图像蒙版)
        for (var step = 0; step < 240; step++)
        {
            // 每 4 步穿插一次用户手动编辑。
            if (step % 4 == 0)
            {
                var curLayers = settings.LocalMasks.Layers.ToList();
                var op = rng.Next(4);
                var idx = rng.Next(curLayers.Count);
                if (op == 0)
                    curLayers[idx] = curLayers[idx].With(adjustments: curLayers[idx].Adjustments with { Shadows = Signed(0.6) });
                else if (op == 1)
                    curLayers[idx] = curLayers[idx].With(inverted: !curLayers[idx].Inverted);
                else if (op == 2)
                {
                    var midY = Math.Round(0.25 + rng.NextDouble() * 0.5, 2);
                    var nextCurve = new ToneCurveShape(ToneCurveMode.Custom, [
                        new ToneCurvePoint(0.0, 0.0), new ToneCurvePoint(0.5, midY), new ToneCurvePoint(1.0, 1.0)
                    ]);
                    curLayers[idx] = curLayers[idx].With(adjustments: curLayers[idx].Adjustments with { ToneCurve = nextCurve });
                }
                else
                    settings.Set(Parameter.Exposure, Math.Clamp(Signed(1.5), -2.0, 2.0));
                settings.LocalMasks = new LocalMaskStackSettings(curLayers);
            }

            var before = settings.Capture().Restore();
            var mode = modes[rng.Next(modes.Length)];
            var action = rng.Next(6);

            if (action == 0)
            {
                var expVal = Signed(0.8);
                var jumpCheck = AgentV25ParameterMapper.CheckLargeJump(
                    new Dictionary<string, object?> { ["light.exposure"] = expVal }, mode, before);
                Assert.DoesNotContain("mask_stack_replace", jumpCheck.Reasons);
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["light.exposure"] = expVal },
                    settings, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks, settings.LocalMasks);
                Assert.Equal(before.SpotHeal, settings.SpotHeal);
                Assert.Equal(before.Geometry, settings.Geometry);
                Assert.Equal(before.Lens, settings.Lens);
                if (mode != "replace")
                {
                    Assert.Equal(before[Parameter.Contrast], settings[Parameter.Contrast], 4);
                    Assert.Equal(before[Parameter.Saturation], settings[Parameter.Saturation], 4);
                }
            }
            else if (action == 1)
            {
                var layers = ListedLayers(before);
                var targetIdx = rng.Next(layers.Count);
                var newExp = Signed(1.5);
                layers[targetIdx]!["adjustments"] = JsonNode.Parse(FormattableString.Invariant($$"""{"light.exposure":{{newExp}}}"""));
                if (rng.Next(2) == 0) layers[targetIdx]!.AsObject().Remove("name");
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(layers) },
                    settings, ref film, mode: mode, units: "ui");
                var expected = before.LocalMasks.Layers.ToList();
                expected[targetIdx] = expected[targetIdx].With(adjustments: expected[targetIdx].Adjustments with { ExposureEv = newExp });
                Assert.Equal(new LocalMaskStackSettings(expected), settings.LocalMasks);
                Assert.Equal(before.SpotHeal, settings.SpotHeal);
                Assert.Equal(before.Geometry, settings.Geometry);
            }
            else if (action == 2)
            {
                var layers = ListedLayers(before);
                var expected = before.LocalMasks.Layers.ToList();
                var sub = rng.Next(3);
                var subjectIdx = expected.FindIndex(l => l.Id == "subject");
                if (sub == 0)
                {
                    var feather = (double)rng.Next(40);
                    layers[subjectIdx]!["components"]![0]!["raster"]!["feather"] = feather;
                    var comps = expected[subjectIdx].Components.ToList();
                    var c0 = comps[0];
                    var r = c0.Raster!;
                    comps[0] = new LocalMaskComponent(LocalMaskComponentKind.Raster, id: c0.Id, op: c0.Op, enabled: c0.Enabled, inverted: c0.Inverted, opacity: c0.Opacity,
                        raster: new LocalMaskRasterParams(r.Width, r.Height, r.Data, r.Source, feather, r.Rect));
                    expected[subjectIdx] = expected[subjectIdx].With(components: comps);
                }
                else if (sub == 1)
                {
                    var opacity = (double)(20 + rng.Next(80));
                    layers[subjectIdx]!["components"]![1]!["opacity"] = opacity;
                    var comps = expected[subjectIdx].Components.ToList();
                    comps[1] = comps[1].With(opacity: opacity);
                    expected[subjectIdx] = expected[subjectIdx].With(components: comps);
                }
                else
                {
                    var first = layers[0]!; layers.RemoveAt(0); layers.Add(first);
                    var firstExpected = expected[0]; expected.RemoveAt(0); expected.Add(firstExpected);
                }
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(layers) },
                    settings, ref film, mode: mode, units: "ui");
                Assert.Equal(new LocalMaskStackSettings(expected), settings.LocalMasks);
            }
            else if (action == 3)
            {
                var layers = ListedLayers(before);
                var badKind = rng.Next(4);
                if (badKind == 0)
                {
                    var subjectIdx = before.LocalMasks.Layers.ToList().FindIndex(l => l.Id == "subject");
                    layers[subjectIdx]!["id"] = "ghost-layer";
                    Assert.Throws<AgentRpcException>(() => AgentV25ParameterMapper.ApplyChanges(
                        new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(layers), ["light.exposure"] = 0.4 },
                        settings, ref film, mode: mode, units: "ui"));
                    Assert.Equal(before.LocalMasks, settings.LocalMasks);
                    Assert.Equal(before[Parameter.Exposure], settings[Parameter.Exposure], 4);
                }
                else if (badKind == 1)
                {
                    var subjectIdx = before.LocalMasks.Layers.ToList().FindIndex(l => l.Id == "subject");
                    layers[subjectIdx]!["components"]![1]!["raster"]!["rect"] = JsonNode.Parse("[0,0,1,1]");
                    Assert.Throws<AgentRpcException>(() => AgentV25ParameterMapper.ApplyChanges(
                        new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(layers), ["light.exposure"] = 0.4 },
                        settings, ref film, mode: mode, units: "ui"));
                    Assert.Equal(before.LocalMasks, settings.LocalMasks);
                    Assert.Equal(before[Parameter.Exposure], settings[Parameter.Exposure], 4);
                }
                else if (badKind == 2)
                {
                    layers.Add(JsonNode.Parse($$"""{"id":"{{layers[0]!["id"]!.GetValue<string>()}}","kind":"radial"}"""));
                    Assert.Throws<AgentRpcException>(() => AgentV25ParameterMapper.ApplyChanges(
                        new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(layers) },
                        settings, ref film, mode: mode, units: "ui"));
                    Assert.Equal(before.LocalMasks, settings.LocalMasks);
                }
                else
                {
                    AgentV25ParameterMapper.ApplyChanges(
                        new Dictionary<string, object?>
                        {
                            ["local.masks"] = JsonSerializer.SerializeToElement(layers),
                            ["masks"] = JsonDocument.Parse("""[{"id":"z","kind":"radial"}]""").RootElement,
                            ["light.contrast"] = 5.0
                        },
                        settings, ref film, mode: mode, units: "ui");
                    Assert.Equal(before.LocalMasks, settings.LocalMasks);
                }
            }
            else if (action == 4)
            {
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["geometry.straighten_degrees"] = Signed(10.0) },
                    settings, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks, settings.LocalMasks);
                Assert.Equal(before.Geometry.CropX, settings.Geometry.CropX, 4);
                Assert.Equal(before.Geometry.QuarterTurns, settings.Geometry.QuarterTurns);
                Assert.Equal(before.SpotHeal, settings.SpotHeal);
            }
            else
            {
                var layers = ListedLayers(before);
                layers.Add(JsonNode.Parse("""{"kind":"radial","adjustments":{"light.exposure":0.2}}"""));
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(layers) },
                    settings, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks.Layers, settings.LocalMasks.Layers.Take(before.LocalMasks.Layers.Count));
                Assert.False(string.IsNullOrEmpty(settings.LocalMasks.Layers[^1].Id));
                var trimmed = ListedLayers(settings);
                trimmed.RemoveAt(trimmed.Count - 1);
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(trimmed) },
                    settings, ref film, mode: "diff", units: "ui");
                Assert.Equal(before.LocalMasks, settings.LocalMasks);
            }
        }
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

    private sealed class MutableMaskEnvironment(
        Func<Adjustments> capture,
        Action<IReadOnlyDictionary<string, object?>> onCommit) : IDarkroomEnvironmentAdapter
    {
        public Adjustments CaptureCurrentSettings() => capture();
        public string? CaptureCurrentFilmId() => null;

        public Task<(byte[] JpegBytes, AgentScopesMetrics Scopes)> RenderAndDiagnoseAsync(
            Adjustments candidateSettings, string? candidateFilmId, IReadOnlyList<AgentRegionAnchor> anchors, CancellationToken cancellationToken) =>
            Task.FromResult((new byte[] { 0xFF, 0xD8, 0xFF, 0xD9 }, new AgentScopesMetrics(
                100, 100, 0.45, 0.1, 0.45, 0.9, 0.8, 0, 0, 0, 0, 20, 40, 1, 1, "balanced",
                [10, 20, 40, 20, 10], new AgentSkinAnchorMetrics(false, 0, 0, true), [], 5, 20, 50, 20, 5)));

        public Task<bool> CommitSettingsAsync(
            Adjustments targetSettings, string? targetFilmId, IReadOnlyDictionary<string, object?> netDiffChanges,
            string summaryLabel, CancellationToken cancellationToken)
        {
            onCommit(netDiffChanges);
            return Task.FromResult(true);
        }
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
