using System.Collections.Concurrent;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
[Trait("Category", "Model")]
public sealed class ObjectMaskRunnerTests
{
    /// <summary>不碰模型的识别：每一步都记下来，可以卡住，等测试放行。</summary>
    private sealed class FakeCore : IObjectMaskCore
    {
        private readonly object gateLock = new();
        private readonly List<string> log = [];
        private readonly Dictionary<string, ManualResetEventSlim> gates = new(StringComparer.Ordinal);
        internal string? Directory = "/model";
        internal Exception? Failure;

        internal string[] Calls { get { lock (gateLock) return [.. log]; } }

        internal ManualResetEventSlim Hold(string name)
        {
            var gate = new ManualResetEventSlim(false);
            lock (gateLock) gates[name] = gate;
            return gate;
        }

        private void Note(string name, string detail = "")
        {
            ManualResetEventSlim? gate;
            lock (gateLock)
            {
                log.Add(name + detail);
                gates.Remove(name, out gate);
            }
            gate?.Wait(TimeSpan.FromSeconds(5));
        }

        public string ModelDirectory(CancellationToken token)
        {
            Note("model");
            return Directory ?? throw new ObjectMaskFailureException(ObjectMaskFailure.ModelMissing);
        }

        public void Open(SubjectMaskPicture image, string modelDirectory, CancellationToken token)
        {
            Note("open", $" {modelDirectory} {image.Width}");
            if (Failure != null) throw Failure;
        }

        private static ObjectSelection Selection(CancellationToken token)
        {
            token.ThrowIfCancellationRequested();
            return new ObjectSelection(new LocalMaskRasterParams(1, 1, "eA==", "sam"), [255], hasFineEdge: true);
        }

        public ObjectSelection? Select(ObjectPrompt prompt, CancellationToken token)
        {
            Note("select", $" {prompt.Points.Count}");
            return Selection(token);
        }

        public ObjectSelection? Refine(ObjectPrompt prompt, long freePixels, long freeCharacters, CancellationToken token)
        {
            Note("refine", $" {freePixels} {freeCharacters}");
            return Selection(token);
        }

        public void Idle() => Note("idle");
        public void Close() => Note("close");
    }

    private sealed class Client
    {
        internal readonly ObjectSelectState State = new();
        internal readonly ObjectMaskRunner Runner;
        internal readonly List<ObjectSelection> Writes = [];
        internal readonly List<(CancellationToken Token, Action<SubjectMaskPicture?, Exception?> Deliver)> Pictures = [];
        internal readonly ObjectMaskPhoto Photo = new(1, ";lens=off", X3fMode.Normal);
        internal readonly ConcurrentQueue<Action> PendingDispatches = new();
        private static readonly SubjectMaskPicture Image = new(new byte[3 * 2 * 4], 3, 2, 12);

        internal Client(FakeCore core) =>
            Runner = new ObjectMaskRunner(core, Apply, action => PendingDispatches.Enqueue(action));

        internal void Pump()
        {
            while (PendingDispatches.TryDequeue(out var action)) action();
        }

        internal void Apply(Func<ObjectSelectState, IReadOnlyList<ObjectSelectState.Effect>> change)
        {
            foreach (var effect in change(State))
            {
                if (effect.Kind == ObjectSelectState.EffectKind.Write)
                {
                    Writes.Add(effect.Selection!);
                    Apply(s => s.Written(effect.Ticket!.Value));
                }
                else
                {
                    Runner.Perform(effect, (token, deliver) => Pictures.Add((token, deliver)), (7, 9));
                }
            }
        }

        internal void DeliverPicture()
        {
            var (_, deliver) = Pictures[0];
            Pictures.RemoveAt(0);
            _ = Task.Run(() => deliver(Image, null));
        }

        internal void WaitUntil(string message, Func<bool> condition)
        {
            var deadline = DateTime.UtcNow.AddSeconds(5);
            while (DateTime.UtcNow < deadline)
            {
                Pump();
                if (condition()) return;
                Thread.Sleep(5);
            }
            Pump();
            Assert.True(condition(), message);
        }
    }

    private static void Open(Client client)
    {
        client.Apply(s => s.Open(client.Photo));
        client.DeliverPicture();
        client.WaitUntil("ready", () => client.State.GetHint(slow: true) == ObjectSelectState.Hint.Draw);
    }

    [Fact]
    public void FromOpenToDone()
    {
        var core = new FakeCore();
        var client = new Client(core);
        Open(client);
        client.Apply(s => s.Draw(new(0, 0, 1, 1)));
        client.WaitUntil("coarse selection", () => client.State.Selection != null);
        Assert.Equal(["model", "open /model 3", "select 0"], core.Calls);
        client.WaitUntil("refined after the pause", () => core.Calls.LastOrDefault() == "refine 7 9");
        client.Apply(s => s.Finish());
        client.WaitUntil("one layer", () => client.Writes.Count == 1 && core.Calls.LastOrDefault() == "idle");
        Assert.Equal("sam;lens=off", client.Writes[0].Raster.Source);
        client.Runner.Dispose();
        client.WaitUntil("nothing stays open", () => core.Calls.LastOrDefault() == "close");
    }

    [Fact]
    public void AMissingModelIsKnownBeforeThePicture()
    {
        var core = new FakeCore { Directory = null };
        var client = new Client(core);
        client.Apply(s => s.Open(client.Photo));
        client.WaitUntil("told at once", () => client.State.GetHint(slow: true) == ObjectSelectState.Hint.ModelMissing);
        Assert.True(client.Pictures[0].Token.IsCancellationRequested);
        client.Pictures[0].Deliver(null, new OperationCanceledException());
        core.Directory = "/model";
        client.Pictures.Clear();
        client.Apply(s => s.ModelInstalled());
        client.DeliverPicture();
        client.WaitUntil("ready", () => client.State.GetHint(slow: true) == ObjectSelectState.Hint.Draw);
        Assert.Equal(["model", "model", "open /model 3"], core.Calls);
    }

    [Fact]
    public void APictureThatComesTooLateOpensNothing()
    {
        var core = new FakeCore();
        var client = new Client(core);
        client.Apply(s => s.Open(client.Photo));
        client.Apply(s => s.Cancel());
        Assert.True(client.Pictures[0].Token.IsCancellationRequested);
        client.DeliverPicture();
        client.WaitUntil("closed", () => core.Calls.Contains("close"));
        Thread.Sleep(50);
        client.Pump();
        Assert.DoesNotContain(core.Calls, c => c.StartsWith("open", StringComparison.Ordinal));
    }

    [Fact]
    public void OnlyTheNewestPromptIsAskedWhileOneRuns()
    {
        var core = new FakeCore();
        var client = new Client(core);
        Open(client);
        using var gate = core.Hold("select");
        client.Apply(s => s.Click(0.1, 0.1));
        for (var i = 2; i <= 6; i++) client.Apply(s => s.Click(0.1 * i, 0.1));
        gate.Set();
        client.WaitUntil("the newest", () => client.State.Selection != null);
        Assert.Equal(["select 1", "select 6"], core.Calls.Where(c => c.StartsWith("select", StringComparison.Ordinal)));
    }

    [Fact]
    public void ANewPromptStopsTheRefinementAndCancelStopsEverything()
    {
        var core = new FakeCore();
        var client = new Client(core);
        Open(client);
        using var gate = core.Hold("refine");
        client.Apply(s => s.Click(0.1, 0.1));
        client.WaitUntil("refining", () => core.Calls.Any(c => c.StartsWith("refine", StringComparison.Ordinal)));
        client.Apply(s => s.Click(0.2, 0.1));
        gate.Set();
        client.WaitUntil("asked again", () => core.Calls.Count(c => c.StartsWith("select", StringComparison.Ordinal)) == 2);
        client.WaitUntil("answered", () => !client.State.IsFinding);

        using var second = core.Hold("refine");
        client.Apply(s => s.Finish());
        client.WaitUntil("refining again", () => core.Calls.Count(c => c.StartsWith("refine", StringComparison.Ordinal)) == 2);
        client.Apply(s => s.Cancel());
        second.Set();
        client.WaitUntil("models released", () => core.Calls.LastOrDefault() == "idle");
        Assert.Empty(client.Writes);
        Assert.False(client.State.IsOpen);
    }

    [Fact]
    public void AnUnknownErrorIsAFailure()
    {
        var core = new FakeCore { Failure = new InvalidOperationException("broken") };
        var client = new Client(core);
        client.Apply(s => s.Open(client.Photo));
        client.DeliverPicture();
        client.WaitUntil("opened once more by itself", () => client.Pictures.Count == 1);
        client.DeliverPicture();
        client.WaitUntil("then says so", () => client.State.GetHint(slow: true) == ObjectSelectState.Hint.FromNotice(ObjectSelectState.NoticeKind.Failed));
    }

    [Fact]
    public async Task QueueRunsInFifoOrderAndWaitForIdleWaitsForClose()
    {
        var core = new FakeCore();
        var client = new Client(core);
        Open(client);
        using var gate = core.Hold("select");
        client.Apply(s => s.Click(0.1, 0.1));
        client.WaitUntil("select started", () => core.Calls.Contains("select 1"));
        Assert.True(client.Runner.IsBusy);
        client.Apply(s => s.Leave());
        var idleWait = client.Runner.WaitForIdleAsync();
        Assert.False(idleWait.IsCompleted);
        gate.Set();
        await idleWait.WaitAsync(TimeSpan.FromSeconds(5));
        Assert.Equal("close", core.Calls[^1]);
    }
}
