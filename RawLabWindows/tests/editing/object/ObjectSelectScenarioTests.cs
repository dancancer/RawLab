using System.Text.Json;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
[Trait("Category", "Model")]
public sealed class ObjectSelectScenarioTests
{
    private sealed record Fixture(int SchemaVersion, Inside Inside, Scenario[] Scenarios);
    private sealed record Inside(int Width, int Height, double[] Rect, int[] Coverage, double[][] Points);
    private sealed record Scenario(string Id, Step[] Steps);
    private sealed record Step(
        string Event, string? Photo, bool? HasRoom, double[]? Drag, double[]? At, int? Hit, int? Times,
        string? Ticket, string? Result, string[]? Effects, string Tool, string? Hint, string? SlowHint,
        string? Mask, string[]? Can, double[]? Box, double[][]? Points, bool? Answer);

    private static readonly string[] AllEvents =
    [
        "open", "draw", "click", "stepBack", "finish", "cancel", "leave", "photoChanged", "modelInstalled",
        "suspend", "resume", "opened", "selected", "settled", "refined", "mayWrite", "written", "notWritten"
    ];

    private static readonly Dictionary<string, ObjectMaskPhoto> Photos = new(StringComparer.Ordinal)
    {
        ["a"] = new(1, ";lens=off", X3fMode.Normal),
        ["aLens"] = new(1, ";lens=ed07aff9", X3fMode.Normal),
        ["aX3f"] = new(1, ";lens=off", X3fMode.Legacy),
        ["b"] = new(2, ";lens=off", X3fMode.Normal)
    };

    private static Fixture LoadFixture()
    {
        var path = Path.Combine(TestInputs.Repo(), "Shared", "fixtures", "object-select-v1.json");
        var fixture = JsonSerializer.Deserialize<Fixture>(File.ReadAllText(path), new JsonSerializerOptions(JsonSerializerDefaults.Web))!;
        Assert.Equal(1, fixture.SchemaVersion);
        return fixture;
    }

    [Fact]
    public void ReplaySharedScenarios()
    {
        var fixture = LoadFixture();
        VerifyInside(fixture.Inside);

        var seenIds = new HashSet<string>(StringComparer.Ordinal);
        var seenEvents = new HashSet<string>(StringComparer.Ordinal);
        foreach (var scenario in fixture.Scenarios)
        {
            Assert.True(seenIds.Add(scenario.Id), $"duplicate scenario id: {scenario.Id}");
            Replay(scenario, seenEvents);
        }
        Assert.Equal(AllEvents.Order(), seenEvents.Order());

        // C11：选定显卡消失时，与 out-of-memory-while-preparing 行为完全一致（不自动重开，用户下次动作才重试）。
        var oom = Assert.Single(fixture.Scenarios, s => s.Id == "out-of-memory-while-preparing");
        var deviceMissing = oom with
        {
            Id = "device-missing-while-preparing",
            Steps = [.. oom.Steps.Select(step => step with
            {
                Result = step.Result == "outOfMemory" ? "deviceMissing" : step.Result,
                Hint = step.Hint == "outOfMemory" ? "deviceMissing" : step.Hint,
                SlowHint = step.SlowHint == "outOfMemory" ? "deviceMissing" : step.SlowHint
            })]
        };
        Replay(deviceMissing, new HashSet<string>(StringComparer.Ordinal));
    }

    [Fact]
    public void RoomAndSelectsOnlyObjects()
    {
        static LocalMaskStackSettings Stack(int count, int side, int chars, string? source = null)
        {
            var raster = new LocalMaskRasterParams(side, side, new string('A', chars), source);
            return new([.. Enumerable.Range(0, count).Select(i =>
                new LocalMaskLayer(id: $"m{i}", components: [new(LocalMaskComponentKind.Raster, id: $"c{i}", raster: raster)]))]);
        }

        Assert.True(new LocalMaskStackSettings().HasRoomForObjectMask());
        Assert.True(Stack(15, 64, 12).HasRoomForObjectMask());
        Assert.False(Stack(16, 64, 12).HasRoomForObjectMask());
        Assert.False(Stack(2, 2048, 12).HasRoomForObjectMask());
        Assert.False(Stack(3, 64, 215_000).HasRoomForObjectMask());
        Assert.Equal(LocalMaskRasterParams.MaxStackPixels - 64L * 64L, Stack(1, 64, 12).FreeRasterBudget().Pixels);
        Assert.Equal(LocalMaskRasterParams.MaxStackDataChars - 12L, Stack(1, 64, 12).FreeRasterBudget().Characters);

        Assert.False(new LocalMaskStackSettings().SelectsOnlyObjects());
        Assert.True(Stack(1, 4, 4, "sam2.1-small/object/1;lens=off").SelectsOnlyObjects());
        Assert.False(Stack(1, 4, 4, "birefnet-lite/subject/1;lens=off").SelectsOnlyObjects());
        var mixed = new LocalMaskStackSettings([
            new LocalMaskLayer(id: "o", components: [new(LocalMaskComponentKind.Raster, id: "c1", raster: new(4, 4, "AAAA", "sam2.1-small/object/1"))]),
            new LocalMaskLayer(id: "s", components: [new(LocalMaskComponentKind.Raster, id: "c2", raster: new(4, 4, "AAAA", "birefnet-lite/subject/1"))])
        ]);
        Assert.False(mixed.SelectsOnlyObjects());
        Assert.Equal(new ObjectPrompt.Point(0, 1, true), new ObjectPrompt.Point(-0.2, 1.5, true));

        // 仅存在物体蒙版且镜头设置变化时，SubjectMaskState 提示「请重新选择物体」而非「主体」。
        var photo = new SubjectMaskPhoto("a.dng", 1, new LensSettings(), X3fMode.Normal);
        var subjectState = new SubjectMaskState(new(
            () => photo, p => p.Lens.Distortion ? ";lens=ed07aff9" : ";lens=off",
            () => true, () => true,
            (_, _, _) => Task.FromResult(new SubjectMaskDetection(SubjectMaskOutcome.NoSubject)),
            (_, _, _) => Task.CompletedTask, _ => 0, (_, _) => true, () => Task.CompletedTask, _ => { }, () => { }));
        subjectState.Sync(Stack(1, 4, 4, "sam2.1-small/object/1;lens=ed07aff9"));
        Assert.Equal(Loc.Text("照片设置已变化，请重新选择物体。"), subjectState.NoticeText());
        subjectState.Sync(new([
            new LocalMaskLayer(id: "o", components: [new(LocalMaskComponentKind.Raster, id: "c1", raster: new(4, 4, "AAAA", "sam2.1-small/object/1;lens=ed07aff9"))]),
            new LocalMaskLayer(id: "s", components: [new(LocalMaskComponentKind.Raster, id: "c2", raster: new(4, 4, "AAAA", "birefnet-lite/subject/1;lens=ed07aff9"))])
        ]));
        Assert.Equal(Loc.Text("照片设置已变化，请重新选择主体。"), subjectState.NoticeText());
    }

    private static void VerifyInside(Inside inside)
    {
        var rect = new LocalMaskRasterRect(inside.Rect[0], inside.Rect[1], inside.Rect[2], inside.Rect[3]);
        var raster = new LocalMaskRasterParams(inside.Width, inside.Height, "eA==", rect: rect);
        var selection = new ObjectSelection(raster, [.. inside.Coverage.Select(v => (byte)v)], hasFineEdge: true);
        Assert.Equal(6, inside.Points.Length);
        foreach (var point in inside.Points)
            Assert.Equal(point[2] == 1, selection.Contains(point[0], point[1]));
    }

    private static void Replay(Scenario scenario, HashSet<string> seenEvents)
    {
        var state = new ObjectSelectState();
        var tickets = new Dictionary<string, ObjectSelectState.Ticket>(StringComparer.Ordinal);
        for (var i = 0; i < scenario.Steps.Length; i++)
        {
            var step = scenario.Steps[i];
            seenEvents.Add(step.Event);
            var label = $"{scenario.Id}, step {i + 1}";
            var count = step.Times ?? 1;
            Assert.True(count >= 1, label);
            string[] lastEffects = [];
            bool? answer = null;
            for (var n = 0; n < count; n++)
            {
                var (rawEffects, mayWrite) = Send(step, state, tickets, label);
                var recorded = Record(rawEffects, state, tickets, label);
                if (n > 0) Assert.Equal(lastEffects, recorded);
                lastEffects = recorded;
                answer = mayWrite;
            }
            AssertLook(step, state, lastEffects, answer, label);
        }
    }

    private static (IReadOnlyList<ObjectSelectState.Effect> Effects, bool? Answer) Send(
        Step step, ObjectSelectState state, Dictionary<string, ObjectSelectState.Ticket> tickets, string label)
    {
        ObjectMaskPhoto Photo() => Photos[step.Photo ?? throw new InvalidOperationException($"{label}: photo")];
        ObjectSelectState.Ticket Ticket() =>
            tickets.TryGetValue(step.Ticket ?? "", out var t) ? t : throw new InvalidOperationException($"{label}: unknown ticket {step.Ticket}");

        return step.Event switch
        {
            "open" => (state.Open(Photo(), step.HasRoom ?? true), null),
            "draw" => (state.Draw(new(step.Drag![0], step.Drag[1], step.Drag[2], step.Drag[3])), null),
            "click" => (state.Click(step.At![0], step.At[1], step.Hit), null),
            "stepBack" => (state.StepBack(), null),
            "finish" => (state.Finish(), null),
            "cancel" => (state.Cancel(), null),
            "leave" => (state.Leave(), null),
            "photoChanged" => (state.PhotoChanged(Photo()), null),
            "modelInstalled" => (state.ModelInstalled(), null),
            "suspend" => (state.Suspend(), null),
            "resume" => (state.Resume(), null),
            "opened" => (state.Opened(Ticket(), ParseOpenFailure(step.Result, label)), null),
            "selected" => (state.Selected(Ticket(), ParseSelectionResult(step.Result, label)), null),
            "settled" => (state.Settled(Ticket()), null),
            "refined" => (state.Refined(Ticket(), ParseSelectionResult(step.Result, label)), null),
            "mayWrite" => ([], state.MayWrite(Ticket(), Photo())),
            "written" => (state.Written(Ticket()), null),
            "notWritten" => (state.NotWritten(Ticket()), null),
            _ => throw new InvalidOperationException($"{label}: unknown event {step.Event}")
        };
    }

    private static string[] Record(
        IReadOnlyList<ObjectSelectState.Effect> effects, ObjectSelectState state,
        Dictionary<string, ObjectSelectState.Ticket> tickets, string label)
    {
        string Name(ObjectSelectState.Ticket ticket)
        {
            var photoKey = Photos.First(p => Equals(p.Value, ticket.Photo)).Key;
            var id = $"{photoKey}.{ticket.Opening}.{ticket.Ask}";
            tickets[id] = ticket;
            return id;
        }
        return [.. effects.Select(effect => effect.Kind switch
        {
            ObjectSelectState.EffectKind.Open => $"open {Name(effect.Ticket!.Value)}",
            ObjectSelectState.EffectKind.Select => CheckPrompt(effect.Prompt, state.Prompt, label, $"select {Name(effect.Ticket!.Value)}"),
            ObjectSelectState.EffectKind.Settle => $"settle {Name(effect.Ticket!.Value)}",
            ObjectSelectState.EffectKind.Refine => CheckPrompt(effect.Prompt, state.Prompt, label, $"refine {Name(effect.Ticket!.Value)}"),
            ObjectSelectState.EffectKind.Write => $"write {Name(effect.Ticket!.Value)} {effect.Selection!.Raster.Source ?? ""}",
            ObjectSelectState.EffectKind.CancelRefine => "cancelRefine",
            ObjectSelectState.EffectKind.Cancel => "cancel",
            ObjectSelectState.EffectKind.Idle => "idle",
            ObjectSelectState.EffectKind.Close => "close",
            _ => throw new InvalidOperationException($"{label}: unknown effect {effect.Kind}")
        })];
    }

    private static string CheckPrompt(ObjectPrompt? actual, ObjectPrompt expected, string label, string text)
    {
        Assert.Equal(expected, actual);
        _ = label;
        return text;
    }

    private static void AssertLook(Step step, ObjectSelectState state, string[] effects, bool? answer, string label)
    {
        var hint = HintName(state.GetHint(slow: false));
        var slowRaw = HintName(state.GetHint(slow: true));
        var slow = slowRaw == hint ? null : slowRaw;
        var tool = state.IsFinishing ? "finishing" : state.IsOpen ? "open" : "closed";
        var can = new List<string>();
        if (state.CanStepBack) can.Add("stepBack");
        if (state.CanFinish) can.Add("finish");
        double[]? box = state.Prompt.Box is { } b ? [b.X0, b.Y0, b.X1, b.Y1] : null;
        double[][] points = [.. state.Prompt.Points.Select(p => new[] { p.X, p.Y, p.Add ? 1.0 : 0.0 })];

        Assert.True(effects.SequenceEqual(step.Effects ?? []), $"{label}: effects [{string.Join(", ", effects)}] != [{string.Join(", ", step.Effects ?? [])}]");
        Assert.True(tool == step.Tool, $"{label}: tool {tool} != {step.Tool}");
        Assert.True(hint == step.Hint, $"{label}: hint {hint} != {step.Hint}");
        Assert.True(slow == step.SlowHint, $"{label}: slowHint {slow} != {step.SlowHint}");
        Assert.True(can.SequenceEqual(step.Can ?? []), $"{label}: can [{string.Join(", ", can)}] != [{string.Join(", ", step.Can ?? [])}]");
        Assert.True((box == null && step.Box == null) || (box != null && step.Box != null && box.SequenceEqual(step.Box)), $"{label}: box");
        var expectedPoints = step.Points ?? [];
        Assert.True(points.Length == expectedPoints.Length && points.Zip(expectedPoints).All(pair => pair.First.SequenceEqual(pair.Second)), $"{label}: points");
        Assert.True(state.Selection?.Raster.Source == step.Mask, $"{label}: mask {state.Selection?.Raster.Source} != {step.Mask}");
        Assert.True(answer == step.Answer, $"{label}: answer {answer} != {step.Answer}");
    }

    private static ObjectMaskFailure? ParseOpenFailure(string? raw, string label) =>
        raw == "ready" ? null : ParseFailure(raw) ?? throw new InvalidOperationException($"{label}: unknown opened result {raw}");

    private static ObjectSelectResult ParseSelectionResult(string? raw, string label)
    {
        if (raw == "nothing") return ObjectSelectResult.Ok(null);
        if (ParseFailure(raw) is { } failure) return ObjectSelectResult.Fail(failure);
        if (raw == null || raw == "ready") throw new InvalidOperationException($"{label}: unexpected result {raw}");
        var raster = new LocalMaskRasterParams(2, 1, "eA==", raw);
        return ObjectSelectResult.Ok(new ObjectSelection(raster, [255, 0], raw.StartsWith("fine", StringComparison.Ordinal)));
    }

    private static ObjectMaskFailure? ParseFailure(string? raw) => raw switch
    {
        "modelMissing" => ObjectMaskFailure.ModelMissing,
        "unsupported" => ObjectMaskFailure.Unsupported,
        "outOfMemory" => ObjectMaskFailure.OutOfMemory,
        "deviceMissing" => ObjectMaskFailure.DeviceMissing,
        "maskTooLarge" => ObjectMaskFailure.MaskTooLarge,
        "cancelled" => ObjectMaskFailure.Cancelled,
        "failed" => ObjectMaskFailure.Failed,
        _ => null
    };

    private static string? HintName(ObjectSelectState.Hint? hint) => hint switch
    {
        null => null,
        { Kind: ObjectSelectState.HintKind.ModelMissing } => "modelMissing",
        { Kind: ObjectSelectState.HintKind.Preparing } => "preparing",
        { Kind: ObjectSelectState.HintKind.Draw } => "draw",
        { Kind: ObjectSelectState.HintKind.Finding } => "finding",
        { Kind: ObjectSelectState.HintKind.Correct } => "correct",
        { Kind: ObjectSelectState.HintKind.StillWrong } => "stillWrong",
        { Kind: ObjectSelectState.HintKind.Refining } => "refining",
        { Kind: ObjectSelectState.HintKind.Notice, Notice: ObjectSelectState.NoticeKind.NothingFound } => "nothingFound",
        { Kind: ObjectSelectState.HintKind.Notice, Notice: ObjectSelectState.NoticeKind.EdgesNotRefined } => "edgesNotRefined",
        { Kind: ObjectSelectState.HintKind.Notice, Notice: ObjectSelectState.NoticeKind.PhotoChanged } => "photoChanged",
        { Kind: ObjectSelectState.HintKind.Notice, Notice: ObjectSelectState.NoticeKind.TooManyPoints } => "tooManyPoints",
        { Kind: ObjectSelectState.HintKind.Notice, Notice: ObjectSelectState.NoticeKind.Failed } => "failed",
        { Kind: ObjectSelectState.HintKind.Notice, Notice: ObjectSelectState.NoticeKind.Unsupported } => "unsupported",
        { Kind: ObjectSelectState.HintKind.Notice, Notice: ObjectSelectState.NoticeKind.MaskTooLarge } => "maskTooLarge",
        { Kind: ObjectSelectState.HintKind.Notice, Notice: ObjectSelectState.NoticeKind.OutOfMemory } => "outOfMemory",
        { Kind: ObjectSelectState.HintKind.Notice, Notice: ObjectSelectState.NoticeKind.DeviceMissing } => "deviceMissing",
        { Kind: ObjectSelectState.HintKind.Notice, Notice: ObjectSelectState.NoticeKind.StackFull } => "stackFull",
        _ => throw new InvalidOperationException($"unknown hint {hint}")
    };
}
