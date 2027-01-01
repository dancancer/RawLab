using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using RawLab.Windows;
using RawLab.Windows.Agent;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Native")]
[Trait("Suite", "default")]
public sealed class AgentRasterMaskTests
{
    private static readonly string[] Blobs = ["eJxjcGj4L6AAAAaDAfA=", "eNrjEpHTMLIBAAI2ANM="];

    internal static LocalMaskStackSettings Stack() => new([
        new LocalMaskLayer(id: "m", name: "Subject", components: [
            new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "c1",
                raster: new LocalMaskRasterParams(3, 2, Blobs[0], "apple-vision/subject/1"))
        ])
    ]);

    internal static Adjustments Apply(object? masks, LocalMaskStackSettings? initial = null, string mode = "diff")
    {
        var settings = new Adjustments { LocalMasks = initial ?? Stack() };
        string? film = null;
        AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["local.masks"] = masks }, settings, ref film, mode: mode);
        return settings;
    }

    private static LocalMaskComponent Mask(string id, int blob) => new(LocalMaskComponentKind.Raster, id: id,
        raster: new LocalMaskRasterParams(3, 2, Blobs[blob], $"test/{blob}", rect: blob == 0 ? new(0.1, 0.25, 0.7, 1) : null));

    private static LocalMaskStackSettings TwoImageLayers() => new([
        new LocalMaskLayer(id: "subject", name: "Subject", components: [
            Mask("person", 0), Mask("dog", 1),
            new LocalMaskComponent(LocalMaskComponentKind.Brush, id: "stroke",
                brush: new LocalMaskBrushParams([new LocalMaskBrushStroke([new LocalMaskPoint(0.2, 0.3)])]))
        ], adjustments: new LocalMaskAdjustments(ExposureEv: 0.5, Contrast: 0.2, Highlights: -0.3)),
        new LocalMaskLayer(id: "sky", name: "Sky", components: [Mask("person", 1)], adjustments: new LocalMaskAdjustments(ExposureEv: -0.5))
    ]);

    private static JsonArray Listed(LocalMaskStackSettings? stack = null)
    {
        var state = JsonSerializer.Serialize(AgentV25ParameterMapper.SnapshotState(
            new Adjustments { LocalMasks = stack ?? TwoImageLayers() }, null, "a.dng", "w", true));
        Assert.All(Blobs, blob => Assert.DoesNotContain(blob.TrimEnd('='), state));
        return JsonNode.Parse(state)!["state_ui"]!["local.masks"]!["layers"]!.AsArray();
    }

    private static string FindRepoRoot()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir != null)
        {
            if (File.Exists(Path.Combine(dir.FullName, "Shared", "fixtures", "agent-mask-edits-v1.json")))
                return dir.FullName;
            dir = dir.Parent;
        }
        throw new DirectoryNotFoundException("Could not locate repo root.");
    }

    [Fact]
    public void AgentStateRoundTripKeepsRasterAndGeometryMasks()
    {
        var state = AgentV25ParameterMapper.SnapshotUIState(new Adjustments { LocalMasks = Stack() }, null)["local.masks"];
        Assert.Equal(Stack(), Apply(state).LocalMasks);

        // 省略 op 等字段的局部补丁按差异合并，仍保留原栅格。
        var patch = JsonDocument.Parse("""[{"id":"m","components":[{"id":"c1","kind":"raster"}]}]""").RootElement;
        Assert.Equal(Stack(), Apply(patch).LocalMasks);

        // 径向渐变参数往返精确保持。
        var radial = new LocalMaskRadialParams(new LocalMaskPoint(0.37, 0.41), 0.19, 0.24, 15.0, 62.0, 50.0);
        var radialStack = new LocalMaskStackSettings([
            new LocalMaskLayer("m1", "Subject", true, false, 100.0,
                [new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, id: "m1-c1", op: LocalMaskOp.Add, radial: radial)],
                new LocalMaskAdjustments(ExposureEv: 0.45))
        ]);
        var ui = AgentV25ParameterMapper.SnapshotUIState(new Adjustments { LocalMasks = radialStack }, null)["local.masks"];
        var rt = Apply(ui, initial: new LocalMaskStackSettings()).LocalMasks;
        var rtComp = Assert.Single(Assert.Single(rt.Layers).Components);
        Assert.Equal(0.37, rtComp.Radial!.Center.X, 4);
        Assert.Equal(0.41, rtComp.Radial!.Center.Y, 4);
        Assert.Equal(0.19, rtComp.Radial!.RadiusX, 4);
        Assert.Equal(0.24, rtComp.Radial!.RadiusY, 4);
    }

    [Fact]
    public void PromptCopyDropsOnlyDataAndEchoIsHarmlessNoOp()
    {
        var state = AgentV25ParameterMapper.SnapshotUIState(new Adjustments { LocalMasks = Stack() }, null)["local.masks"];
        var prompt = JsonSerializer.SerializeToElement(LocalMaskRasterParams.WithoutData(state));
        var raster = prompt.GetProperty("layers")[0].GetProperty("components")[0].GetProperty("raster");
        Assert.False(raster.TryGetProperty("data", out _));
        Assert.Equal(3, raster.GetProperty("width").GetInt32());

        // 规则 7：把 get_state 返回的无 data 蒙版原样发回是零变化（含 HDR 模式也无害）。
        foreach (var isHdr in new[] { false, true })
        {
            var res = AgentV25ParameterMapper.ResolveMaskEdit(
                new Dictionary<string, object?> { ["local.masks"] = prompt }, Stack(), isHdr);
            Assert.False(res.IsRefused);
            Assert.False(res.HasChanges);
            Assert.Equal(0, res.Added + res.Changed + res.Removed);
        }
        Assert.Equal(Stack(), Apply(prompt).LocalMasks);
        Assert.Null(LocalMaskRasterParams.WithoutData(null));
    }

    [Fact]
    public void AgentsEditImageMasksDifferentiallyWithoutTheirData()
    {
        var original = TwoImageLayers();
        foreach (var mode in new[] { "diff", "absolute", "replace" })
        {
            var echo = Apply(JsonSerializer.SerializeToElement(Listed()), original, mode).LocalMasks;
            Assert.Equal(original, echo);
        }

        // 规则 1+4：只发新图层，已存图层原封不动，新图层追加在末尾。
        var added = Apply(
            JsonDocument.Parse("""[{"id":"haze","kind":"luminance_range","low":0.5,"adjustments":{"light.exposure":0.2}}]""").RootElement,
            original).LocalMasks;
        Assert.Equal(["subject", "sky", "haze"], added.Layers.Select(l => l.Id));
        Assert.Equal(original.Layers, added.Layers.Take(2));

        // 规则 2+3：只点名一个组件的不透明度与一个滑块，其余组件、栅格与滑块全部保留。
        var faded = Apply(
            JsonDocument.Parse("""[{"id":"subject","components":[{"id":"person","opacity":40}],"adjustments":{"light.exposure":1.25}}]""").RootElement,
            original).LocalMasks;
        Assert.Equal(40, faded.Layers[0].Components[0].Opacity);
        Assert.Equal(1.25, faded.Layers[0].Adjustments.ExposureEv, 4);
        Assert.Equal(0.2, faded.Layers[0].Adjustments.Contrast, 4);
        Assert.Equal(-0.3, faded.Layers[0].Adjustments.Highlights, 4);
        Assert.Equal(original.Layers[0].Components.Select(c => c.Raster), faded.Layers[0].Components.Select(c => c.Raster));
        Assert.Equal(original.Layers[1], faded.Layers[1]);

        // 规则 3：修改栅格羽化，其余字段保留。
        var soft = Apply(
            JsonDocument.Parse("""[{"id":"subject","components":[{"id":"person","raster":{"feather":20}}]}]""").RootElement,
            original).LocalMasks;
        Assert.Equal(new LocalMaskRasterParams(3, 2, Blobs[0], "test/0", 20, new(0.1, 0.25, 0.7, 1)), soft.Layers[0].Components[0].Raster);
        Assert.Equal(original.Layers[1], soft.Layers[1]);

        // 规则 5：显式 remove 删图层；删光图层最后一个组件被拒绝（missing_data）。
        var removed = Apply(JsonDocument.Parse("""[{"id":"subject","remove":true}]""").RootElement, original).LocalMasks;
        Assert.Equal([original.Layers[1]], removed.Layers);

        var rmLastComp = AgentV25ParameterMapper.ResolveMaskEdit(
            new Dictionary<string, object?> { ["local.masks"] = JsonDocument.Parse("""[{"id":"sky","components":[{"id":"person","remove":true}]}]""").RootElement },
            original, isHdr: false);
        Assert.True(rmLastComp.IsRefused);
        Assert.Equal(Native.AgentMaskEditReason.MissingData, rmLastComp.Reason);
        Assert.Contains("remove the layer instead", rmLastComp.Detail);

        // 规则 5：[] 与 null 都是无变化空操作。
        foreach (var emptyJson in new[] { "[]", "{\"layers\":[]}", "null" })
        {
            var res = AgentV25ParameterMapper.ResolveMaskEdit(
                new Dictionary<string, object?> { ["local.masks"] = JsonDocument.Parse(emptyJson).RootElement },
                original, isHdr: false);
            Assert.False(res.IsRefused);
            Assert.False(res.HasChanges);
        }
    }

    [Fact]
    public void SharedFixtureClientSmokeCasesMatchCore()
    {
        var fixturePath = Path.Combine(FindRepoRoot(), "Shared", "fixtures", "agent-mask-edits-v1.json");
        using var doc = JsonDocument.Parse(File.ReadAllText(fixturePath));
        var presets = doc.RootElement.GetProperty("stored_presets");
        var cases = doc.RootElement.GetProperty("cases").EnumerateArray()
            .Where(c => c.TryGetProperty("client_smoke", out var smoke) && smoke.ValueKind == JsonValueKind.True)
            .ToList();
        Assert.True(cases.Count >= 15, $"Expected >= 15 client_smoke cases, got {cases.Count}");

        foreach (var c in cases)
        {
            var id = c.GetProperty("id").GetString()!;
            var storedKey = c.GetProperty("stored").GetString()!;
            var stored = JsonSerializer.Deserialize<LocalMaskStackSettings>(presets.GetProperty(storedKey).GetRawText())!;
            var editEl = c.GetProperty("edit");
            var res = AgentV25ParameterMapper.ResolveMaskEdit(
                new Dictionary<string, object?> { ["local.masks"] = editEl.Clone(), ["light.contrast"] = 4.0 },
                stored, isHdr: false);

            var expectedReason = c.GetProperty("expected_reason").GetString()!;
            Assert.Equal(expectedReason, Native.WireReason(res.Reason));

            var settings = new Adjustments { LocalMasks = stored.Copy() };
            string? film = null;
            var applied = AgentV25ParameterMapper.ApplyChanges(
                new Dictionary<string, object?> { ["local.masks"] = editEl.Clone(), ["light.contrast"] = 4.0 },
                settings, ref film, mode: "diff", units: "ui");
            Assert.Contains("light.contrast", applied);

            if (expectedReason == "ok")
            {
                Assert.False(res.IsRefused, id);
                var expectedStack = c.TryGetProperty("expected_unchanged", out var unch) && unch.ValueKind == JsonValueKind.True
                    ? stored
                    : JsonSerializer.Deserialize<LocalMaskStackSettings>(c.GetProperty("expected_masks").GetRawText())!;
                Assert.Equal(expectedStack, settings.LocalMasks);
                Assert.Equal(c.GetProperty("expected_counts").GetProperty("added").GetInt32(), res.Added);
                Assert.Equal(c.GetProperty("expected_counts").GetProperty("changed").GetInt32(), res.Changed);
                Assert.Equal(c.GetProperty("expected_counts").GetProperty("removed").GetInt32(), res.Removed);
            }
            else
            {
                Assert.True(res.IsRefused, id);
                Assert.Equal(stored, settings.LocalMasks);
                Assert.DoesNotContain("local.masks", applied);
            }
        }
    }

    [Fact]
    public async Task RefusalsUseThreeLocalizedMessagesAndEnglishProtocolDetails()
    {
        var original = TwoImageLayers();

        // 1. HDR 模式有实际改动 -> hdr_unsupported，本地化提示 1。
        var hdrRes = AgentV25ParameterMapper.ResolveMaskEdit(
            new Dictionary<string, object?> { ["local.masks"] = JsonDocument.Parse("""[{"id":"new","kind":"radial"}]""").RootElement },
            original, isHdr: true);
        Assert.True(hdrRes.IsRefused);
        Assert.Equal(Native.AgentMaskEditReason.HdrUnsupported, hdrRes.Reason);
        Assert.Equal(Loc.Text("HDR 模式下无法编辑蒙版，已保留原有蒙版。"), hdrRes.UiRefusal);

        // 2. 图像蒙版不匹配 -> raster_mismatch，本地化提示 2。
        var badRaster = AgentV25ParameterMapper.ResolveMaskEdit(
            new Dictionary<string, object?> { ["local.masks"] = JsonDocument.Parse("""[{"id":"subject","components":[{"id":"person","kind":"raster","raster":{"width":99}}]}]""").RootElement },
            original, isHdr: false);
        Assert.True(badRaster.IsRefused);
        Assert.Equal(Native.AgentMaskEditReason.RasterMismatch, badRaster.Reason);
        Assert.Equal(Loc.Text("找不到对应的图像蒙版，已保留当前照片中的蒙版。"), badRaster.UiRefusal);

        // 3. 其余全部拒绝原因（多份列表 / 重复 id / 未知 kind / 格式错误等）合并为统一本地化提示 3。
        var multiRes = AgentV25ParameterMapper.ResolveMaskEdit(
            new Dictionary<string, object?>
            {
                ["local.masks"] = JsonDocument.Parse("""[{"id":"a","kind":"radial"}]""").RootElement,
                ["masks"] = JsonDocument.Parse("""[{"id":"b","kind":"linear"}]""").RootElement
            },
            original, isHdr: false);
        Assert.True(multiRes.IsRefused);
        Assert.Equal(Native.AgentMaskEditReason.MultipleLists, multiRes.Reason);
        Assert.Equal(Loc.Text("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。"), multiRes.UiRefusal);

        var nestedMaskStack = new Dictionary<string, object?>
        {
            ["mask_stack"] = JsonDocument.Parse("""[{"id":"a","kind":"radial"}]""").RootElement
        };
        AgentV25ParameterMapper.AddMaskStack(nestedMaskStack, JsonDocument.Parse("""[{"id":"b","kind":"linear"}]""").RootElement);
        var sameAliasMulti = AgentV25ParameterMapper.ResolveMaskEdit(nestedMaskStack, original, isHdr: false);
        Assert.True(sameAliasMulti.IsRefused);
        Assert.Equal(Native.AgentMaskEditReason.MultipleLists, sameAliasMulti.Reason);

        var dupRes = AgentV25ParameterMapper.ResolveMaskEdit(
            new Dictionary<string, object?> { ["local.masks"] = JsonDocument.Parse("""[{"id":"sky","kind":"radial"},{"id":"sky","kind":"linear"}]""").RootElement },
            original, isHdr: false);
        Assert.True(dupRes.IsRefused);
        Assert.Equal(Native.AgentMaskEditReason.DuplicateId, dupRes.Reason);
        Assert.Equal(Loc.Text("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。"), dupRes.UiRefusal);

        // 4. 暗房助手拒绝不匹配的图像蒙版时，跳过蒙版部分、应用其余调整并记录本地化提示。
        var badAssistant = await new DarkroomAgentOrchestrator(
                new StepSequenceClient(
                [
                    new AgentVlmPlannerResponse("Bad raster", new Dictionary<string, object?>
                    {
                        ["light.contrast"] = 3.0,
                        ["local.masks"] = JsonDocument.Parse("""[{"id":"subject","components":[{"id":"person","kind":"raster","raster":{"width":99}}]}]""").RootElement
                    }, Done: true)
                ]), new MaskEnvironment())
            .RunAsync("darken", AgentVlmProviderConfig.Default, null, zeroWritePreview: true);
        Assert.Equal(original, badAssistant.FinalSettings.LocalMasks);
        Assert.Equal(["light.contrast"], badAssistant.NetDiff.Keys);
        var step = Assert.Single(badAssistant.Steps);
        Assert.Contains("local.masks", step.ClampedOrScrubbedFields);
        Assert.Equal(Loc.Text("找不到对应的图像蒙版，已保留当前照片中的蒙版。"), step.MaskRefusalNotice);
    }

    [Fact]
    public async Task MultiStepAssistantSeesPreviousStepMasksAndFormatsLocalizedSummary()
    {
        // 规则 8（Finding 26）：第 1 步新增图层 darker，第 2 步基于第 1 步结果修改 darker 并删除 sky，提案重放结果完全一致。
        var env = new MaskEnvironment();
        var client = new StepSequenceClient(
        [
            new AgentVlmPlannerResponse("Step 1: add darker", new Dictionary<string, object?>
            {
                ["light.contrast"] = 2.0,
                ["local.masks"] = JsonDocument.Parse("""[{"id":"darker","kind":"linear","adjustments":{"light.exposure":-0.8}}]""").RootElement
            }, Done: false),
            new AgentVlmPlannerResponse("Step 2: tweak darker & remove sky & tweak subject", new Dictionary<string, object?>
            {
                ["local.masks"] = JsonDocument.Parse("""[{"id":"darker","adjustments":{"light.exposure":-1.2}},{"id":"subject","adjustments":{"light.exposure":0.9}},{"id":"sky","remove":true}]""").RootElement
            }, Done: true)
        ]);
        var run = await new DarkroomAgentOrchestrator(client, env)
            .RunAsync("multi-step masks", AgentVlmProviderConfig.Default, null, zeroWritePreview: true, maxSteps: 2);
        Assert.True(run.Succeeded);
        Assert.Equal(["subject", "darker"], run.FinalSettings.LocalMasks.Layers.Select(l => l.Id));
        Assert.Equal(0.9, run.FinalSettings.LocalMasks.Layers[0].Adjustments.ExposureEv, 4);
        Assert.Equal(-1.2, run.FinalSettings.LocalMasks.Layers[1].Adjustments.ExposureEv, 4);

        // 提案预览重放 netDiff 结果必须与 FinalSettings 完全一致。
        var resolved = DarkroomAgentOrchestrator.ResolveProposal(run, env.CaptureCurrentSettings(), null);
        Assert.Equal(run.FinalSettings.LocalMasks, resolved.PreviewSettings.LocalMasks);

        // 提案卡片摘要只显示 > 0 的增/改/删计数，单复数正确。
        var summary111 = AgentV25ParameterMapper.SummarizeMaskChanges(run.BaseMasks!, run.FinalSettings.LocalMasks);
        Assert.Equal(
            string.Join(" · ", [Loc.Text("新增 1 个蒙版"), Loc.Text("修改 1 个蒙版"), Loc.Text("删除 1 个蒙版")]),
            summary111);

        var addedTwo = Apply(
            JsonDocument.Parse("""[{"id":"a","kind":"radial"},{"id":"b","kind":"linear"}]""").RootElement,
            TwoImageLayers()).LocalMasks;
        var summary200 = AgentV25ParameterMapper.SummarizeMaskChanges(TwoImageLayers(), addedTwo);
        Assert.Equal(Loc.Format("新增 {0} 个蒙版", 2), summary200);
    }

    // 助手把算好的蒙版写成差异列表，预览和应用再合并一次；两次的结果必须相同。
    [Fact]
    public void MaskEditListRebuildsTheSameMasks()
    {
        var two = TwoImageLayers();
        LocalMaskLayer Twin(string name) => new(id: "twin", name: name, components: [new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: "t1")]);
        var full = new LocalMaskLayer(id: "full", name: "Full", components: Enumerable.Range(1, LocalMaskLimits.MaxComponentsPerLayer)
            .Select(i => new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: $"f{i}")));
        var stored = new LocalMaskStackSettings([
            two.Layers[0].With(adjustments: two.Layers[0].Adjustments with { ToneCurve = new(ToneCurveMode.Custom, [new(0, 0), new(0.5, 0.72), new(1, 1)]) }),
            two.Layers[1].With(components: [Mask("person", 0).With(raster: new LocalMaskRasterParams(3, 2, Blobs[0], "test/0", 12, new(0.1, 0.25, 0.7, 1)))]),
            Twin("Twin 1"), Twin("Twin 2"), full
        ]);
        LocalMaskStackSettings With(int index, Func<LocalMaskLayer, LocalMaskLayer> change) =>
            new(stored.Layers.Select((l, i) => i == index ? change(l) : l));
        LocalMaskLayer Image(LocalMaskLayer layer, LocalMaskRasterParams raster) =>
            layer.With(components: [new LocalMaskComponent(LocalMaskComponentKind.Raster, id: layer.Components[0].Id, raster: raster)]);
        var targets = new Dictionary<string, LocalMaskStackSettings>
        {
            ["one slider"] = With(0, l => l.With(adjustments: l.Adjustments with { Contrast = 0.4 })),
            ["sliders and curve back to zero"] = With(0, l => l.With(adjustments: new LocalMaskAdjustments())),
            ["feather off"] = With(1, l => Image(l, l.Components[0].Raster! with { Feather = 0 })),
            ["another image over the whole photo"] = With(1, l => Image(l, new LocalMaskRasterParams(3, 2, Blobs[1]))),
            ["name removed"] = With(1, l => l.With(name: "")),
            ["one of 16 components replaced"] = With(4, l => l.With(components: l.Components.Skip(1).Append(new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, id: "f17")))),
            ["new image layer with its data"] = new([.. stored.Layers, new LocalMaskLayer(id: "own", components: [Mask("o1", 1)])]),
            ["layer removed"] = new(stored.Layers.Skip(1))
        };
        foreach (var (label, target) in targets)
        {
            var list = AgentV25ParameterMapper.DiffMaskEditList(stored, target);
            var replay = AgentV25ParameterMapper.ResolveMaskEdit(new Dictionary<string, object?> { ["local.masks"] = list }, stored, isHdr: false);
            Assert.False(replay.IsRefused, $"{label}: {replay.Reason} {replay.Detail}");
            Assert.True(target.Equals(replay.Stack), label);
            Assert.NotEqual("", AgentV25ParameterMapper.SummarizeMaskChanges(stored, target));
        }
    }

    // 旧版本“选择主体”生成的图层，组件没有编号。
    [Fact]
    public async Task AssistantKeepsImageMasksStoredWithoutComponentIds()
    {
        var two = TwoImageLayers();
        var stored = new LocalMaskStackSettings([
            two.Layers[1].With(components: two.Layers[1].Components.Select(c => new LocalMaskComponent(c.Kind, raster: c.Raster))), two.Layers[0]
        ]);
        Assert.Equal("", stored.Layers[0].Components[0].Id);
        var settings = new Adjustments { LocalMasks = stored };

        var state = AgentV25ParameterMapper.SnapshotUIState(settings, null)["local.masks"];
        var echo = AgentV25ParameterMapper.ResolveMaskEdit(
            new Dictionary<string, object?> { ["local.masks"] = LocalMaskRasterParams.WithoutData(state) }, stored, isHdr: false);
        Assert.False(echo.IsRefused, echo.Detail);
        Assert.False(echo.HasChanges);

        var run = await new DarkroomAgentOrchestrator(
                new StepSequenceClient([
                    new AgentVlmPlannerResponse("Darken", new Dictionary<string, object?>
                    {
                        ["local.masks"] = JsonDocument.Parse("""[{"id":"sky","adjustments":{"light.exposure":-1}}]""").RootElement
                    }, Done: false),
                    new AgentVlmPlannerResponse("Add", new Dictionary<string, object?>
                    {
                        ["local.masks"] = JsonDocument.Parse("""[{"id":"haze","kind":"linear"}]""").RootElement
                    }, Done: true)
                ]),
                new MutableMaskEnvironment(() => new Adjustments { LocalMasks = stored }, _ => { }))
            .RunAsync("darken the sky", AgentVlmProviderConfig.Default, null, zeroWritePreview: true, maxSteps: 2);
        Assert.True(run.Succeeded, run.FailureReason);
        var preview = DarkroomAgentOrchestrator.ResolveProposal(run, settings, null).PreviewSettings.LocalMasks;
        Assert.Equal(run.FinalSettings.LocalMasks, preview);
        Assert.Equal(["sky", "subject", "haze"], preview.Layers.Select(l => l.Id));
        Assert.Equal(-1, preview.Layers[0].Adjustments.ExposureEv, 4);
        Assert.Equal(stored.Layers[0].Components[0].Raster, Assert.Single(preview.Layers[0].Components).Raster);
        Assert.Equal(two.Layers[0], preview.Layers[1]);

        // 每一步只写这一步改了什么。
        Assert.Equal([Loc.Text("修改 1 个蒙版"), Loc.Text("新增 1 个蒙版")], run.Steps.Select(s => s.AppliedChanges["local.masks"]));
    }

    [Fact]
    public async Task AssistantProposalKeepsLaterMaskEditsAndPreviewMatchesApply()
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

        var unchanged = DarkroomAgentOrchestrator.ResolveProposal(result, baseSettings, null);
        Assert.Null(unchanged.MaskRefusal);
        Assert.True(unchanged.DiffChanges.ContainsKey("local.masks"));
        Assert.Equal(["subject", "sky", "darker"], unchanged.PreviewSettings.LocalMasks.Layers.Select(l => l.Id));

        var userEdited = baseSettings.Capture().Restore();
        userEdited.LocalMasks = new LocalMaskStackSettings([
            new LocalMaskLayer(
                id: "subject", name: "Subject", components: TwoImageLayers().Layers[0].Components,
                adjustments: new LocalMaskAdjustments(ExposureEv: 1.1, Contrast: 0.2, Highlights: -0.3)),
            TwoImageLayers().Layers[1],
            new LocalMaskLayer(
                id: "user-added", name: "User Mask",
                components: [new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, id: "user-added-c1")],
                adjustments: new LocalMaskAdjustments(ExposureEv: 0.35))
        ]);

        // 方案只加一层：用户后来改过的和新加的图层都原样保留。
        var resolved = DarkroomAgentOrchestrator.ResolveProposal(result, userEdited, null);
        Assert.Null(resolved.MaskRefusal);
        Assert.Equal(userEdited.LocalMasks.Layers, resolved.PreviewSettings.LocalMasks.Layers.Take(3));
        Assert.Equal(["subject", "sky", "user-added", "darker"], resolved.PreviewSettings.LocalMasks.Layers.Select(l => l.Id));

        var applied = userEdited.Capture().Restore();
        string? film = null;
        AgentV25ParameterMapper.ApplyChanges(
            resolved.DiffChanges, applied, ref film, mode: "diff", units: "ui", disambiguateDiffTargets: false);
        Assert.Equal(resolved.PreviewSettings.LocalMasks, applied.LocalMasks);
        Assert.Equal(resolved.PreviewSettings[Parameter.Contrast], applied[Parameter.Contrast], 4);

        // 方案改的正是用户后来改过的图层：蒙版部分不应用，其他调整照常。
        var touchesSubject = result with
        {
            NetDiff = new Dictionary<string, object?>(result.NetDiff)
            {
                ["local.masks"] = JsonDocument.Parse("""[{"id":"subject","amount":40}]""").RootElement
            }
        };
        var skipped = DarkroomAgentOrchestrator.ResolveProposal(touchesSubject, userEdited, null);
        Assert.Equal(Native.AgentMaskEditReason.ChangedSinceRead, skipped.MaskRefusal);
        Assert.Equal(["light.contrast"], skipped.DiffChanges.Keys);
        Assert.Equal(userEdited.LocalMasks, skipped.PreviewSettings.LocalMasks);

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
        // 直接写入时交出的是相对计划开始时的改动，由窗口并到照片现在的蒙版上。
        Assert.True(direct.Succeeded);
        Assert.Equal(["light.contrast", "local.masks"], committedDiff!.Keys.Order());
        var committed = AgentV25ParameterMapper.ResolveMaskEdit(committedDiff, userEdited.LocalMasks, isHdr: false, direct.BaseMasks);
        Assert.Equal(resolved.PreviewSettings.LocalMasks, committed.Stack);
    }

    [Fact]
    public async Task PlanStoppedDuringItsLastRenderGivesNoProposal()
    {
        using var stop = new CancellationTokenSource();
        var renders = 0;
        var environment = new MutableMaskEnvironment(() => new Adjustments { LocalMasks = TwoImageLayers() }, _ => { }, () => { if (++renders == 2) stop.Cancel(); });
        var client = new StepSequenceClient([new AgentVlmPlannerResponse("Brighten", new Dictionary<string, object?> { ["light.exposure"] = 0.4 }, Done: true)]);
        var run = await new DarkroomAgentOrchestrator(client, environment)
            .RunAsync("brighten", AgentVlmProviderConfig.Default, null, zeroWritePreview: true, cancellationToken: stop.Token);
        Assert.Equal(2, renders);
        Assert.False(run.Succeeded);
        Assert.True(run.CancelledByUser);
    }

    [Theory]
    [InlineData("diff", 3, 1, 0)]
    [InlineData("diff", 0, -1, 3)]
    [InlineData("diff", 2, 7, 1)]
    [InlineData("replace", 1, 5, 1)]
    [InlineData("replace", 1, -1, 3)]
    public void QuarterTurnsGoRoundInsteadOfBeingClamped(string mode, int current, double turns, int expected)
    {
        var settings = new Adjustments { Geometry = new GeometrySettings() with { QuarterTurns = current } };
        var changes = new Dictionary<string, object?> { ["geometry.quarter_turns"] = turns };
        var report = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(
            changes, mode, AgentV25ParameterMapper.SnapshotUIState(settings, null), isHdrEditing: false);
        Assert.Empty(report.ClampedFields);
        Assert.Equal(mode == "diff" ? expected - current : expected, Convert.ToDouble(report.SanitizedChanges["geometry.quarter_turns"]));

        string? film = null;
        AgentV25ParameterMapper.ApplyChanges(changes, settings, ref film, mode: mode, units: "ui");
        Assert.Equal(expected, settings.Geometry.QuarterTurns);
    }

    [Fact]
    public void ReplaceModeWithoutMaskOrGeometryPreservesUserWork()
    {
        var originalMasks = TwoImageLayers();
        var originalHeal = new SpotHealSettings([new SpotHealItem(id: "dust-1", radius: 0.02, target: new SpotHealPoint(0.4, 0.3))]);
        var originalGeometry = new GeometrySettings(0.1, 0.15, 0.75, 0.70, 1, true, false, 4.5, 0.0, 0.0);
        var originalLens = new LensSettings(Distortion: true, Tca: true, AutoCrop: true, Manual: true, ProfileId: "test-lens", Vignetting: true, DefringePurpleAmount: 3.0);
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

        string? film = null;
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["light.exposure"] = 0.4 },
            settings, ref film, mode: "replace", units: "ui");

        Assert.Equal(0.4, settings[Parameter.Exposure], 4);
        Assert.Equal(1.0, settings[Parameter.Contrast], 4);
        Assert.Equal(originalMasks, settings.LocalMasks);
        Assert.Equal(originalHeal, settings.SpotHeal);
        Assert.Equal(originalGeometry, settings.Geometry);
        Assert.Equal(originalLens, settings.Lens);
        Assert.True(settings.AIDenoiseEnabled);
        Assert.Equal(65.0, settings.AIDenoiseStrength, 4);
    }

    [Fact]
    public void PartialMaskAdjustmentsDotPercentAndDualSpellingConflict()
    {
        var customCurve = new ToneCurveShape(ToneCurveMode.Custom, [
            new ToneCurvePoint(0.0, 0.0), new ToneCurvePoint(0.5, 0.72), new ToneCurvePoint(1.0, 1.0)
        ]);
        var richAdj = new LocalMaskAdjustments(
            ExposureEv: 0.5, Contrast: 0.25, Highlights: -0.35, Shadows: 0.4,
            Saturation: 0.15, Clarity: 0.3, ToneCurve: customCurve);
        var start = new LocalMaskStackSettings([
            new LocalMaskLayer(id: "subject", name: "My Subject", enabled: true, inverted: true, amount: 75,
                components: [Mask("person", 0)], adjustments: richAdj)
        ]);

        // 带点号始终按百分制（含 -1..1）；只改点名滑块，保留未点名滑块与色调曲线。
        var edited = Apply(
            JsonDocument.Parse("""[{"id":"subject","adjustments":{"light.exposure":1.25,"light.contrast":1,"light.highlights":1,"light.shadows":-0.5}}]""").RootElement,
            start).LocalMasks;
        var layer = Assert.Single(edited.Layers);
        Assert.Equal(1.25, layer.Adjustments.ExposureEv, 5);
        Assert.Equal(0.01, layer.Adjustments.Contrast, 5);
        Assert.Equal(-0.01, layer.Adjustments.Highlights, 5);
        Assert.Equal(-0.005, layer.Adjustments.Shadows, 5);
        Assert.Equal(0.15, layer.Adjustments.Saturation, 5);
        Assert.Equal(0.3, layer.Adjustments.Clarity, 5);
        Assert.Equal(customCurve, layer.Adjustments.ToneCurve);
        Assert.Equal("My Subject", layer.Name);
        Assert.True(layer.Inverted);
        Assert.Equal(75, layer.Amount, 4);

        // 同一条目内双拼写异值拒绝（malformed）。
        var conflict = AgentV25ParameterMapper.ResolveMaskEdit(
            new Dictionary<string, object?> { ["local.masks"] = JsonDocument.Parse("""[{"id":"subject","adjustments":{"contrast":0.2,"light.contrast":50}}]""").RootElement },
            start, isHdr: false);
        Assert.True(conflict.IsRefused);
        Assert.Equal(Native.AgentMaskEditReason.Malformed, conflict.Reason);
    }

    [Fact]
    public void ProposalCacheAndHdrToggleDoNotPoisonMasks()
    {
        var baseMasks = TwoImageLayers();
        var sdrBase = new Adjustments { LocalMasks = baseMasks.Copy() };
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
                ["local.masks"] = JsonDocument.Parse("""[{"id":"sky-hdr-toggle","kind":"linear","adjustments":{"light.exposure":-1.0}}]""").RootElement
            },
            AllClampedOrScrubbedFields: [],
            PreservedExistingMasks: false,
            FinalSettings: sdrBase.Capture().Restore(),
            FinalFilmId: null,
            BaseMasks: baseMasks.Copy());

        var cache = new DarkroomProposalResolutionCache();

        var hdrSettings = new Adjustments { LocalMasks = baseMasks.Copy(), HDR = new HDRSettings { Mode = HDRMode.Hdr } };
        var hdrResolved = DarkroomAgentOrchestrator.ResolveProposal(proposal, hdrSettings, null, cache: cache);
        Assert.Equal(baseMasks, hdrResolved.PreviewSettings.LocalMasks);
        Assert.Equal(0, cache.MaskDecodeCount);

        var sdrLive = new Adjustments { LocalMasks = baseMasks.Copy() };
        var sdrResolved = DarkroomAgentOrchestrator.ResolveProposal(proposal, sdrLive, null, cache: cache);
        var applied = sdrLive.Capture().Restore();
        string? appliedFilm = null;
        AgentV25ParameterMapper.ApplyChanges(
            sdrResolved.DiffChanges, applied, ref appliedFilm, mode: "diff", units: "ui", disambiguateDiffTargets: false);

        Assert.Equal(3, sdrResolved.PreviewSettings.LocalMasks.Layers.Count);
        Assert.Contains(sdrResolved.PreviewSettings.LocalMasks.Layers, l => l.Id == "sky-hdr-toggle");
        Assert.Equal(applied.LocalMasks, sdrResolved.PreviewSettings.LocalMasks);
        Assert.Equal(1, cache.MaskDecodeCount);

        for (var i = 0; i < 5; i++)
        {
            sdrLive.Set(Parameter.Contrast, 1.0 + i * 0.05);
            _ = DarkroomAgentOrchestrator.ResolveProposal(proposal, sdrLive, null, cache: cache);
        }
        Assert.Equal(1, cache.MaskDecodeCount);

        // 用户改了别的图层才重新合并一次，之后拖滑块仍然不重复解压。
        sdrLive.LocalMasks = new LocalMaskStackSettings([baseMasks.Layers[0].With(amount: 60), baseMasks.Layers[1]]);
        for (var i = 0; i < 5; i++)
        {
            sdrLive.Set(Parameter.Contrast, 1.0 - i * 0.05);
            var merged = DarkroomAgentOrchestrator.ResolveProposal(proposal, sdrLive, null, cache: cache).PreviewSettings.LocalMasks;
            Assert.Equal([60, 100, 100], merged.Layers.Select(l => l.Amount));
        }
        Assert.Equal(2, cache.MaskDecodeCount);
    }

    [Fact]
    public async Task ApplyInlineHdrLookDuringProposalPreviewUpdatesStoredSettings()
    {
        var storedSettings = new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Hdr, Exposure = 0.0 } };
        var previewSettings = new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Hdr, Exposure = 0.8 } };
        var expectedLook = new HDRLookSettings(Sha256: new string('a', 64), Name: "Test HDR Silver", Strength: 1.0);
        HDRSettings? loadInput = null;
        var markedEdited = false;
        var aiJob = new AIDenoiseJob((_, _, _) => { });
        var aiDiag = new AIDiagnosticStore(Path.Combine(Path.GetTempPath(), "rawlab-4d-win-diag"));
        var host = new PreviewRenderCoordinator.Host(
            GetFile: () => "photo.dng", GetLut: () => null, GetSettings: () => previewSettings,
            GetOpenRevision: () => 1, GetEditRevision: () => 1, IsReady: () => false, IsSyncing: () => false,
            SetSyncing: _ => { }, IsInteracting: () => false, IsClosing: () => false, IsExporting: () => false,
            IsTransformActive: () => false, GetTransformGeneration: () => 0, GetTransformTool: () => TransformTool.Geometry,
            IsPreviewResizeEnabled: () => false, StopPreviewResize: () => { }, StartPreviewResize: () => { },
            GetExactReady: () => true, SetExactReady: _ => { }, GetRenderFailed: () => false, SetRenderFailed: _ => { },
            GetAutoAdjusting: () => false, SetAutoAdjusting: _ => { }, GetAppPaths: () => AppPaths.Default,
            GetAiDiagnostics: () => aiDiag, GetAiPreference: () => new AIGpuPreference(), GetAiJob: () => aiJob,
            GetRequestedGpuMode: () => 0, GetRequestedAIBackend: () => 0, ResolveAIModelDirectory: () => null,
            IsAIResultReady: () => true, ReconcileAI: () => { }, HandleAIFailure: _ => false,
            GetPreviewGeometry: () => new GeometrySettings(), GetPreviewLens: () => new LensSettings(),
            SetTransformPreviewReady: _ => { }, SetGeometryCanvasSize: (_, _) => { }, RefreshCropDraft: () => { },
            GetHslAccepted: () => (null, null, default), SetHslAccepted: (_, _, _) => { }, SetSourceNativeSize: _ => { },
            CacheCurrentPhotoPreview: _ => { }, SetAcceptedPhotoPreviewResources: _ => { },
            GetViewportSourceWidth: () => 0, SetViewportSourceSize: (_, _) => { }, GetCanvasPreviewLongEdge: () => 2000,
            GetIsReferenceCurrent: () => false, IsInspectionNeedsReference: () => false, RefreshViewingFrames: () => { },
            RefreshRenderLabels: () => { }, RefreshControls: () => { }, UpdateBusy: () => { }, Report: _ => { },
            SetStatus: (_, _) => { }, RenderScheduled: () => { }, DeliverRenderNotices: (_, _, _, fallback) => fallback,
            AfterRenderFailure: () => { }, ClearPendingAllReset: () => { }, QueuePendingReset: () => { },
            CancelProcessingMigration: () => { }, TryFinishPendingProcessingMigration: () => { },
            RefreshOpenViewSourceAsync: (_, _, _) => { }, RecordPhotoImport: _ => { },
            RecordExactPreviewBreadcrumb: _ => { }, RecordPreviewError: _ => { }, ClearAiNotReady: () => { },
            CancelCanvasProbeInputs: () => { }, FinishClose: () => { }, DispatchUi: a => a(),
            AcceptProbeResult: (_, _, _) => { }, AcceptWbProbeResult: (_, _, _) => { },
            MarkEdited: () => markedEdited = true, PrepareAdjustmentCommand: () => true);

        using var coordinator = new PreviewRenderCoordinator();
        await coordinator.ApplyInlineHDRLookAsync(hdr => { loadInput = hdr; return hdr.WithLook(expectedLook); }, host, () => storedSettings);
        Assert.True(markedEdited);
        Assert.NotNull(loadInput);
        Assert.Equal(0.0, loadInput!.Exposure, 6);
        Assert.Equal(expectedLook, storedSettings.HDR!.Look);
        Assert.Null(previewSettings.HDR!.Look);

        markedEdited = false;
        var secondLook = new HDRLookSettings(Sha256: new string('b', 64), Name: "Should Not Write After Leaving HDR", Strength: 0.75);
        coordinator.InlineHdrLookPrepared = () => { storedSettings.HDR = storedSettings.HDR! with { Mode = HDRMode.Sdr }; return Task.CompletedTask; };
        await coordinator.ApplyInlineHDRLookAsync(hdr => hdr.WithLook(secondLook), host, () => storedSettings);
        Assert.False(markedEdited);
        Assert.Equal(HDRMode.Sdr, storedSettings.HDR!.Mode);
        Assert.Equal(expectedLook, storedSettings.HDR!.Look);
    }

    [Fact]
    public void MaskThatLutoolsCannotDecodeLeavesTheStoredMask()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be loadable.");
        var state = JsonSerializer.Serialize(AgentV25ParameterMapper.SnapshotUIState(new Adjustments { LocalMasks = Stack() }, null)["local.masks"]);
        var damaged = state.Replace("DAfA=", "DAfE=");
        Assert.NotEqual(state, damaged);

        var okRes = AgentV25ParameterMapper.ResolveMaskEdit(
            new Dictionary<string, object?> { ["local.masks"] = JsonDocument.Parse(state).RootElement }, Stack(), isHdr: false);
        Assert.False(okRes.IsRefused);

        var badRes = AgentV25ParameterMapper.ResolveMaskEdit(
            new Dictionary<string, object?> { ["local.masks"] = JsonDocument.Parse(damaged).RootElement }, Stack(), isHdr: false);
        Assert.True(badRes.IsRefused);
        Assert.Equal(Native.AgentMaskEditReason.RasterMismatch, badRes.Reason);
        Assert.Equal(Stack(), Apply(JsonDocument.Parse(damaged).RootElement).LocalMasks);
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
        var brushComp = new LocalMaskComponent(
            LocalMaskComponentKind.Brush, id: "stroke-1",
            brush: new LocalMaskBrushParams([
                new LocalMaskBrushStroke([new LocalMaskPoint(0.25, 0.35), new LocalMaskPoint(0.45, 0.55)], 0.06)
            ]));
        var settings = new Adjustments
        {
            LocalMasks = new LocalMaskStackSettings([
                new LocalMaskLayer("subject", "Subject", true, false, 80, [Mask("person", 0), Mask("dog", 1), brushComp],
                    new LocalMaskAdjustments(ExposureEv: 0.5, Contrast: 0.25, Highlights: -0.3, Shadows: 0.35, Clarity: 0.2, ToneCurve: curveA)),
                new LocalMaskLayer("sky", "Sky", true, false, 90,
                    [new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: "grad")],
                    new LocalMaskAdjustments(ExposureEv: -0.4, Contrast: 0.15, Saturation: -0.1, ToneCurve: curveB))
            ]),
            SpotHeal = new SpotHealSettings([new SpotHealItem(id: "dust-1", radius: 0.02, target: new SpotHealPoint(0.4, 0.3))]),
            Geometry = new GeometrySettings(0.1, 0.1, 0.8, 0.8, 1, false, false, 3.0, 0.0, 0.0)
        };
        string? film = null;
        string[] modes = ["diff", "absolute", "replace"];
        double Signed(double maxAbs) => Math.Round((rng.NextDouble() * 2.0 - 1.0) * maxAbs, 2);

        for (var step = 0; step < 120; step++)
        {
            if (step % 4 == 0)
            {
                var cur = settings.LocalMasks.Layers.ToList();
                var idx = rng.Next(cur.Count);
                cur[idx] = cur[idx].With(adjustments: cur[idx].Adjustments with { Shadows = Signed(0.6) });
                settings.LocalMasks = new LocalMaskStackSettings(cur);
            }
            var before = settings.Capture().Restore();
            var mode = modes[rng.Next(modes.Length)];
            var action = rng.Next(5);

            if (action == 0)
            {
                // 把 get_state 原样发回必须零变化。
                var listed = Listed(before.LocalMasks);
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonSerializer.SerializeToElement(listed) },
                    settings, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks, settings.LocalMasks);
            }
            else if (action == 1)
            {
                // 只发一个图层的局部调整：另一图层及该图层未点名的滑块/曲线/笔画/栅格完全不变。
                var targetIdx = rng.Next(before.LocalMasks.Layers.Count);
                var targetId = before.LocalMasks.Layers[targetIdx].Id;
                var newExp = Signed(1.5);
                var edit = JsonDocument.Parse(FormattableString.Invariant($$$"""[{"id":"{{{targetId}}}","adjustments":{"light.exposure":{{{newExp}}}}}]""")).RootElement;
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = edit },
                    settings, ref film, mode: mode, units: "ui");
                var expected = before.LocalMasks.Layers.ToList();
                expected[targetIdx] = expected[targetIdx].With(adjustments: expected[targetIdx].Adjustments with { ExposureEv = newExp });
                Assert.Equal(new LocalMaskStackSettings(expected), settings.LocalMasks);
            }
            else if (action == 2)
            {
                // 新增图层再显式删除：回到原栈。
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonDocument.Parse("""[{"kind":"radial","adjustments":{"light.exposure":0.2}}]""").RootElement },
                    settings, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks.Layers.Count + 1, settings.LocalMasks.Layers.Count);
                var newId = settings.LocalMasks.Layers[^1].Id;
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["local.masks"] = JsonDocument.Parse($$"""[{"id":"{{newId}}","remove":true}]""").RootElement },
                    settings, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks, settings.LocalMasks);
            }
            else if (action == 3)
            {
                // 拒绝的蒙版修改保留全部蒙版，但其余非蒙版字段照常生效。
                var applied = AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?>
                    {
                        ["local.masks"] = JsonDocument.Parse("""[{"id":"subject","components":[{"id":"person","raster":{"width":999}}]}]""").RootElement,
                        ["geometry.straighten_degrees"] = Signed(5.0)
                    },
                    settings, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks, settings.LocalMasks);
                Assert.Contains("geometry.straighten_degrees", applied);
                Assert.DoesNotContain("local.masks", applied);
            }
            else
            {
                // 全局调整不触碰蒙版/污点/几何。
                AgentV25ParameterMapper.ApplyChanges(
                    new Dictionary<string, object?> { ["light.exposure"] = Signed(0.8) },
                    settings, ref film, mode: mode, units: "ui");
                Assert.Equal(before.LocalMasks, settings.LocalMasks);
                Assert.Equal(before.SpotHeal, settings.SpotHeal);
                Assert.Equal(before.Geometry, settings.Geometry);
            }
        }
    }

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

    private sealed class StepSequenceClient(IReadOnlyList<AgentVlmPlannerResponse> responses) : IAgentVlmClient
    {
        private int index;
        public Task<AgentVlmPlannerResponse> PlanNextStepAsync(AgentVlmPlanRequest request, CancellationToken cancellationToken = default)
        {
            var resp = responses[Math.Min(index++, responses.Count - 1)];
            return Task.FromResult(resp);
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
        Action<IReadOnlyDictionary<string, object?>> onCommit,
        Action? onRender = null) : IDarkroomEnvironmentAdapter
    {
        public Adjustments CaptureCurrentSettings() => capture();
        public string? CaptureCurrentFilmId() => null;

        public Task<(byte[] JpegBytes, AgentScopesMetrics Scopes)> RenderAndDiagnoseAsync(
            Adjustments candidateSettings, string? candidateFilmId, IReadOnlyList<AgentRegionAnchor> anchors, CancellationToken cancellationToken)
        {
            onRender?.Invoke();
            return Task.FromResult((new byte[] { 0xFF, 0xD8, 0xFF, 0xD9 }, new AgentScopesMetrics(
                100, 100, 0.45, 0.1, 0.45, 0.9, 0.8, 0, 0, 0, 0, 20, 40, 1, 1, "balanced",
                [10, 20, 40, 20, 10], new AgentSkinAnchorMetrics(false, 0, 0, true), [], 5, 20, 50, 20, 5)));
        }

        public Task<bool> CommitSettingsAsync(
            Adjustments targetSettings, string? targetFilmId, IReadOnlyDictionary<string, object?> netDiffChanges,
            string summaryLabel, CancellationToken cancellationToken)
        {
            onCommit(netDiffChanges);
            return Task.FromResult(true);
        }
    }
}
