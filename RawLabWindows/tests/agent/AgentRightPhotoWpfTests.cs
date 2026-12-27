using System.Diagnostics;
using System.IO;
using System.IO.Pipes;
using System.Text;
using System.Text.Json;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows.Agent;
using Xunit;

namespace RawLab.Windows.Tests;

/// <summary>#785：修改落在助手看过的那张照片上，用户后来的改动优先，没应用的部分用界面语言说明。</summary>
[Collection("Wpf")]
public sealed class AgentRightPhotoWpfTests
{
    private const string OtherPhoto = "AI 助手的修改是给另一张照片的，没有应用。";
    private const string NotApplied = "AI 助手的修改没有应用。";
    private const string NotRead = "AI 助手没有看到最新的蒙版，已保留当前蒙版。";
    private const string Hdr = "HDR 模式下无法编辑蒙版，已保留原有蒙版。";

    private static string RepoRoot
    {
        get
        {
            var dir = AppContext.BaseDirectory;
            while (dir != null && !File.Exists(Path.Combine(dir, "Shared", "fixtures", "agent-mask-edits-v1.json"))) dir = Path.GetDirectoryName(dir);
            return dir ?? throw new DirectoryNotFoundException("Could not locate repo root.");
        }
    }

    /// <summary>一个窗口、两张照片，外部助手经命名管道连接。</summary>
    private sealed class Editor : IDisposable
    {
        private readonly string root = Path.Combine(Path.GetTempPath(), "rawlab-right-photo-" + Guid.NewGuid().ToString("N"));
        private readonly List<double> rendered = [];
        private NamedPipeClientStream? pipe;
        private StreamReader? reader;
        private StreamWriter? writer;
        private int lastId;
        internal readonly MainWindow Window;
        internal readonly string A, B;

        internal Editor(bool raw = false)
        {
            Directory.CreateDirectory(root);
            (A, B) = (Path.Combine(root, raw ? "a.dng" : "a.png"), Path.Combine(root, raw ? "b.dng" : "b.png"));
            var image = BitmapSource.Create(240, 160, 96, 96, PixelFormats.Pbgra32, null,
                Enumerable.Repeat(new byte[] { 60, 90, 200, 255 }, 240 * 160).SelectMany(pixel => pixel).ToArray(), 240 * 4); // 有颜色，目标调整才取得到样
            image.Freeze();
            foreach (var photo in new[] { A, B })
            {
                if (raw) { File.Copy(Path.Combine(RepoRoot, "lutools", "tests", "fixtures", "bayer-demosaic.dng"), photo); continue; }
                var encoder = new PngBitmapEncoder();
                encoder.Frames.Add(BitmapFrame.Create(image));
                using var stream = File.Create(photo);
                encoder.Save(stream);
            }
            Window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), width: 1200, height: 800);
            Window.GpuMode.SelectedIndex = 1;
            var frame = new RenderedImage(image, null, new uint[768], 0, 0, 0, null, 0, NativeWidth: 240, NativeHeight: 160);
            if (!raw)
                Window.RenderPreviewHook = (_, settings, _, _, _, _, _) =>
                {
                    lock (rendered) rendered.Add(settings[Parameter.Exposure]);
                    return new PreviewFrame(frame, frame);
                };
            // 真实鼠标松开时会同步触发 LostMouseCapture；测试里没有真正的捕获，按同样的顺序触发。
            Window.ResultCanvas.ReleaseMouseCaptureOverride = () =>
                Window.ResultCanvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0) { RoutedEvent = Mouse.LostMouseCaptureEvent });
            Window.Show();
            Controller.AutoTakeoverDecisionForTesting = true;
            Open(A);
        }

        internal AgentSessionController Controller => Window.AgentController;
        internal LocalMaskStackSettings Masks => Window.Settings.LocalMasks;
        internal double Exposure => Math.Round(Window.Settings[Parameter.Exposure], 4);
        internal string Status => Window.Status.Text;
        internal string LastStep => Controller.Steps[^1].Summary;
        internal double Amount(string id) => Masks.Layers.Single(l => l.Id == id).Amount;
        internal SavedEdit? Stored(string photo) => Window.EditStoreInstance!.ReadState(photo).Edit;
        /// <summary>画面上现在是按多少曝光渲染的。</summary>
        internal double ShownExposure() { Settle(); lock (rendered) return Math.Round(rendered[^1], 4); }

        internal void Settle() =>
            WpfTestHost.PumpUntil(() => Window.ExactReady && !Window.SchedulerBusy && !Window.PreviewResizeTimer.IsEnabled);

        internal void Open(string photo)
        {
            Window.OpenFile(photo);
            Settle();
            Assert.Equal(photo, Window.CurrentFile, ignoreCase: true);
        }

        internal void UserSets(LocalMaskStackSettings masks)
        {
            Window.ApplyMaskStackEditForTests(masks, commit: true);
            Assert.True(Window.SaveEditsForTests());
        }

        internal void UserSets(string id, double amount) =>
            UserSets(new(Masks.Layers.Select(l => l.Id == id ? l.With(amount: amount) : l)));

        internal void SaveInOtherProcess(LocalMaskStackSettings masks)
        {
            var saved = Window.CurrentEditRecord!;
            new EditStore(Window.Paths.EditsDirectory).SaveState(saved.Identity,
                saved.Edit! with { Settings = saved.Edit.Settings with { LocalMasks = masks } });
        }

        internal void Undo() => Window.RunPhotoHistoryForTests(undo: true);

        private async Task<JsonElement> Line(string method, object parameters)
        {
            await writer!.WriteLineAsync(JsonSerializer.Serialize(new { jsonrpc = "2.0", id = ++lastId, method, @params = parameters }));
            return JsonDocument.Parse((await reader!.ReadLineAsync())!).RootElement;
        }

        internal JsonElement Call(string method, object? parameters = null)
        {
            var server = Window.AgentIpcServerInstance!;
            var reply = Task.Run(async () =>
            {
                if (pipe == null)
                {
                    pipe = new NamedPipeClientStream(".", server.PipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
                    await pipe.ConnectAsync(5000);
                    reader = new StreamReader(pipe, new UTF8Encoding(false), leaveOpen: true);
                    writer = new StreamWriter(pipe, new UTF8Encoding(false), leaveOpen: true) { AutoFlush = true, NewLine = "\n" };
                    var discovery = JsonDocument.Parse(File.ReadAllText(server.DiscoveryFilePath)).RootElement;
                    await Line("auth.authenticate", new { token = discovery.GetProperty("token").GetString() });
                }
                return await Line(method, parameters ?? new { });
            });
            WpfTestHost.PumpUntil(() => reply.IsCompleted);
            return reply.GetAwaiter().GetResult();
        }

        internal JsonElement Read()
        {
            var reply = Call("get_state");
            Assert.Equal(Window.CurrentFile, reply.GetProperty("result").GetProperty("photo_path").GetString());
            return reply.GetProperty("result");
        }

        internal JsonElement Edit(string? masks = null, double? exposure = null, string session = "s", string? target = null, string? note = null)
        {
            var changes = new Dictionary<string, object?>();
            if (exposure != null) changes["light.exposure"] = exposure;
            if (masks != null) changes["local.masks"] = Json(masks);
            var parameters = new Dictionary<string, object?> { ["session_id"] = session, ["changes"] = changes };
            if (target != null) parameters["target_photo_path"] = target;
            if (note != null) parameters["source_note"] = note;
            return Call("apply_edits", parameters);
        }

        internal void Release(string session = "s")
        {
            Call("release", new { session_id = session });
            WpfTestHost.PumpUntil(() => !Window.IsAgentTakeoverLocked && Window.ResultCanvas.IsEnabled);
        }

        /// <summary>确认窗口弹出后执行一次；之后还开着就替用户关掉，免得测试一直等下去。</summary>
        internal Func<bool> WhenAsked(Action<AgentTakeoverConfirmationWindow> act)
        {
            var (asked, stuck) = (false, false);
            var clock = Stopwatch.StartNew();
            var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(20) };
            timer.Tick += (_, _) =>
            {
                var prompt = Application.Current.Windows.OfType<AgentTakeoverConfirmationWindow>().FirstOrDefault(w => w.IsVisible);
                if (prompt == null) { if (asked) timer.Stop(); return; }
                if (!asked) { asked = true; clock.Restart(); act(prompt); }
                else if (clock.Elapsed > TimeSpan.FromSeconds(3)) { stuck = true; timer.Stop(); prompt.Close(); }
            };
            timer.Start();
            return () => asked && !stuck;
        }

        internal static void Allow(AgentTakeoverConfirmationWindow prompt) =>
            WpfTestHost.Click(WpfTestHost.Descendants<Button>(prompt).Single(b => AutomationProperties.GetAutomationId(b) == "agent.confirm.allow"));

        internal DarkroomAgentRunResult? Plan(bool preview, Dictionary<string, object?> changes, Action? whilePlanning = null, string goal = "edit")
        {
            var run = Window.RunDarkroomAssistantAsync(goal, preview, new MockScriptedVlmClient(request =>
            {
                if (request.StepIndex > 1) return new AgentVlmPlannerResponse("Done", new Dictionary<string, object?>(), "diff", Done: true);
                if (whilePlanning != null) Window.Dispatcher.Invoke(whilePlanning);
                return new AgentVlmPlannerResponse("Edit", changes, "diff", Done: true);
            }));
            WpfTestHost.PumpUntil(() => run.IsCompleted);
            return run.GetAwaiter().GetResult();
        }

        private FrameworkElement Part(string id) => Logical(Window.DarkroomAssistantHost).OfType<FrameworkElement>()
            .Single(e => AutomationProperties.GetAutomationId(e) == id);

        /// <summary>方案卡片上的文字；卡片没有显示时为空。</summary>
        internal string Card => Part("assistant.proposalCard") is { Visibility: Visibility.Visible } card
            ? string.Join("\n", Logical(card).OfType<TextBlock>().Where(t => t.Visibility == Visibility.Visible).Select(t => t.Text))
            : "";

        internal string Notice => ((TextBlock)Part("assistant.noticeBanner")).Text;

        private static IEnumerable<DependencyObject> Logical(DependencyObject root) =>
            LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>().SelectMany(c => Logical(c).Prepend(c));

        public void Dispose()
        {
            pipe?.Dispose();
            Window.UpdateQuitApproved = true;
            Window.Close();
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    private static JsonElement Json(string text) => JsonDocument.Parse(text).RootElement;

    private static LocalMaskLayer Layer(string id, double amount = 100) => new(id: id, name: id, amount: amount,
        components: [new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, id: id + "-c")],
        adjustments: new LocalMaskAdjustments(ExposureEv: 0.2));

    private static LocalMaskStackSettings Stack(params LocalMaskLayer[] layers) => new(layers);

    private static string? Reason(JsonElement reply) => reply.GetProperty("error").GetProperty("data").GetProperty("reason").GetString();

    private static string? MaskReason(JsonElement reply) => reply.GetProperty("result").GetProperty("mask_edit").GetProperty("reason").GetString();

    private static string[] Fields(JsonElement reply, string name) =>
        [.. reply.GetProperty("result").GetProperty(name).EnumerateArray().Select(f => f.GetString()!)];

    private static void Run(Action<Editor> test, bool raw = false) => WpfTestHost.Run(() =>
    {
        using var editor = new Editor(raw);
        test(editor);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void UnknownLookIsNamedAsLeftOut() => Run(editor =>
    {
        editor.Read();
        var look = new { kind = "builtin", id = "nope.cube" };
        JsonElement Send(Dictionary<string, object?> changes) => editor.Call("apply_edits", new Dictionary<string, object?> { ["session_id"] = "s", ["changes"] = changes });

        var both = Send(new() { ["looks.reference"] = look, ["light.exposure"] = 0.5 });
        Assert.Equal(["light.exposure"], Fields(both, "applied_fields"));
        Assert.Equal(["looks.reference"], Fields(both, "clamped_fields"));
        Assert.Equal(0.5, editor.Exposure);
        Assert.Null(editor.Window.CurrentLut);

        var only = Send(new() { ["looks.reference"] = look });
        Assert.Empty(Fields(only, "applied_fields"));
        Assert.Equal(["looks.reference"], Fields(only, "clamped_fields"));

        var preview = editor.Call("render_preview", new { adjustments_override = new { changes = new Dictionary<string, object?> { ["looks.reference"] = look } } });
        Assert.Contains("looks.reference", preview.GetProperty("error").GetProperty("message").GetString());
        editor.Release();
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void LookAskedForInHdrIsNamedAsLeftOut() => Run(editor =>
    {
        editor.Window.Settings.SetHDRMode(true, sourceIsHDR: true, cameraRaw: true);
        editor.Window.MarkEditedForTests();
        Assert.True(editor.Window.SaveEditsForTests());
        editor.Read();
        var changes = new Dictionary<string, object?> { ["looks.reference"] = new { kind = "recipe", id = MasterRecipe.All[0].Id }, ["light.exposure"] = 0.5 };

        var reply = editor.Call("apply_edits", new { session_id = "s", changes });
        Assert.Equal(["light.exposure"], Fields(reply, "applied_fields"));
        Assert.Equal(["looks.reference"], Fields(reply, "clamped_fields"));

        var preview = editor.Call("render_preview", new { adjustments_override = new { changes } });
        Assert.Contains("looks.reference", preview.GetProperty("error").GetProperty("message").GetString());
        editor.Release();
    }, raw: true);

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void EditMadeForAnotherPhotoIsRefusedBeforeAsking() => Run(editor =>
    {
        void AssertRefused(JsonElement reply)
        {
            Assert.Equal(-32602, reply.GetProperty("error").GetProperty("code").GetInt32());
            Assert.Equal("photo_mismatch", Reason(reply));
            Assert.False(editor.Window.IsAgentTakeoverLocked); // 自动允许已打开：走到确认这一步就会锁上
            Assert.Equal(Loc.Text(OtherPhoto), editor.Status);
        }

        AssertRefused(editor.Edit(exposure: 0.3, target: editor.B));
        AssertRefused(editor.Edit(exposure: 0.3, target: editor.A + ".gone"));
        Assert.Empty(editor.Controller.Steps);
        Assert.Null(editor.Stored(editor.A));
        Assert.Null(editor.Stored(editor.B));
        foreach (var method in new[] { "render_preview", "get_scopes" })
        {
            editor.Window.SetStatusForTests("x");
            Assert.Equal("photo_mismatch", Reason(editor.Call(method, new { target_photo_path = editor.B })));
            Assert.Equal("x", editor.Status); // 只是看一眼，没有修改可说
        }

        // 同一张照片换个写法，或者经过目录链接，仍是这一张。
        var folder = Path.GetDirectoryName(editor.A)!;
        var link = Path.Combine(folder, "link");
        using (var mklink = Process.Start(new ProcessStartInfo("cmd.exe", $"/c mklink /J \"{link}\" \"{folder}\"") { CreateNoWindow = true })!) mklink.WaitForExit();
        foreach (var name in new[] { editor.A.ToUpperInvariant().Replace('\\', '/'), Path.Combine(link, "a.png") })
            Assert.True(editor.Edit(exposure: 0.1, target: name).TryGetProperty("result", out _), name);
        Assert.Equal(0.2, editor.Exposure);
        Directory.Delete(link);
        editor.Release();

        // 从没读过，但点名改过 A：之后不点名的修改也算给 A。
        editor.Open(editor.B);
        AssertRefused(editor.Edit(exposure: 0.3));
        editor.Open(editor.A);

        // 没点名时按上次读的照片算，放开接管之后也一样。
        editor.Read();
        editor.Open(editor.B);
        AssertRefused(editor.Edit(exposure: 0.3));
        editor.Open(editor.A);
        Assert.True(editor.Edit(exposure: 0.3).GetProperty("result").GetProperty("applied").GetBoolean());
        editor.Release();
        editor.Open(editor.B);
        AssertRefused(editor.Edit(exposure: 0.3));
        Assert.Null(editor.Stored(editor.B));

        editor.Read();
        Assert.Equal(["light.exposure"], Fields(editor.Edit(exposure: 0.4), "applied_fields"));
        Assert.Equal(0.4, editor.Exposure);
        Assert.Equal(0.5, editor.Stored(editor.A)!.Settings.Restore()[Parameter.Exposure], 4);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void SwitchingThePhotoWhileAskingCancelsTheEditButNotTheSession() => Run(editor =>
    {
        editor.Controller.AutoTakeoverDecisionForTesting = null;
        editor.Read();
        var closed = editor.WhenAsked(_ => editor.Window.OpenFile(editor.B));
        var reply = editor.Edit(exposure: 0.3);
        Assert.Equal(-32602, reply.GetProperty("error").GetProperty("code").GetInt32());
        Assert.Equal("photo_changed", Reason(reply));
        Assert.True(closed(), "the prompt did not close with the photo");
        Assert.False(editor.Window.IsAgentTakeoverLocked);
        editor.Settle();
        Assert.Equal(Loc.Text(OtherPhoto), editor.Status);
        Assert.Equal(Loc.Text(OtherPhoto), editor.LastStep);
        Assert.Null(editor.Stored(editor.A));
        Assert.Null(editor.Stored(editor.B));

        // 用户没有拒绝：读过新照片后，同一个会话可以再问。
        editor.Read();
        editor.WhenAsked(Editor.Allow);
        Assert.Equal(["light.exposure"], Fields(editor.Edit(exposure: 0.3), "applied_fields"));
        Assert.Equal(0.3, editor.Exposure);
        Assert.Null(editor.Stored(editor.A));
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void AnotherPhotoDropsTheAssistantCardAndItsPlan() => Run(editor =>
    {
        var window = editor.Window;
        window.SetAssistantSidebarVisible(true);
        void AssertNothingShown()
        {
            Assert.Equal("", editor.Card);
            Assert.Equal("", editor.Notice);
            Assert.Empty(window.AssistantTracesForTests);
            Assert.Null(window.LastAssistantErrorForTests);
            Assert.False(editor.Controller.IsAssistantPreviewActive);
        }

        Assert.True(editor.Plan(true, new() { ["light.exposure"] = 0.3 })!.Succeeded);
        Assert.Contains("light.exposure", editor.Card);
        Assert.Equal(0.3, editor.ShownExposure());
        editor.Open(editor.B);
        AssertNothingShown();
        Assert.Equal(0, editor.ShownExposure());
        window.ApplyZeroWriteProposal();
        Assert.Null(editor.Stored(editor.B));

        // 停下之后马上换照片：晚到的步骤和结果都不再显示。
        editor.Open(editor.A);
        Assert.False(editor.Plan(true, new() { ["light.exposure"] = 0.3 }, () =>
        {
            editor.Controller.StopActiveTakeover();
            window.OpenFile(editor.B);
        })!.Succeeded);
        editor.Settle();
        AssertNothingShown();

        // 计划完成时开着的已经不是那张照片。
        editor.Open(editor.A);
        Assert.False(editor.Plan(true, new() { ["light.exposure"] = 0.3 }, () => window.CurrentFile = editor.B)!.Succeeded);
        AssertNothingShown();
        window.CurrentFile = editor.A;

        // 停下的计划后来才结束，不能把已经重新开始的那次放开。
        using ManualResetEventSlim first = new(), second = new();
        Task<DarkroomAgentRunResult?> Start(ManualResetEventSlim gate) => window.RunDarkroomAssistantAsync("edit", true, new MockScriptedVlmClient(request =>
        {
            gate.Wait();
            var changes = new Dictionary<string, object?>();
            if (request.StepIndex == 1) changes["light.exposure"] = 0.2;
            return new AgentVlmPlannerResponse("Edit", changes, "diff", Done: true);
        }));
        var stopped = Start(first);
        editor.Controller.StopActiveTakeover();
        var running = Start(second);
        first.Set();
        WpfTestHost.PumpUntil(() => stopped.IsCompleted);
        Assert.True(window.IsAgentTakeoverLocked);
        second.Set();
        WpfTestHost.PumpUntil(() => running.IsCompleted);
        Assert.False(window.IsAgentTakeoverLocked);
        Assert.True(running.GetAwaiter().GetResult()!.Succeeded);
        Assert.Contains("light.exposure: 0.2", editor.Card);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void SharedKnownMaskCasesHoldThroughReadAndEdit() => Run(editor =>
    {
        using var doc = JsonDocument.Parse(File.ReadAllText(Path.Combine(RepoRoot, "Shared", "fixtures", "agent-mask-edits-v1.json")));
        LocalMaskStackSettings Preset(JsonElement name) =>
            JsonSerializer.Deserialize<LocalMaskStackSettings>(doc.RootElement.GetProperty("stored_presets").GetProperty(name.GetString()!).GetRawText())!;
        var cases = doc.RootElement.GetProperty("cases").EnumerateArray()
            .Where(c => c.TryGetProperty("client_known", out var flag) && flag.GetBoolean()).ToList();
        Assert.Equal(12, cases.Count);
        foreach (var c in cases)
        {
            var id = c.GetProperty("id").GetString()!;
            if (c.GetProperty("known") is { ValueKind: JsonValueKind.String } known)
            {
                editor.UserSets(Preset(known));
                editor.Read();
            }
            var stored = Preset(c.GetProperty("stored"));
            editor.UserSets(stored);
            var exposure = editor.Exposure;
            var reply = editor.Edit(c.GetProperty("edit").GetRawText(), exposure: 0.01, session: id);

            var reason = c.GetProperty("expected_reason").GetString();
            Assert.True(reason == MaskReason(reply), $"{id}: {reply}");
            var expected = c.TryGetProperty("expected_masks", out var masks)
                ? JsonSerializer.Deserialize<LocalMaskStackSettings>(masks.GetRawText())! : stored;
            Assert.True(expected.Equals(editor.Masks), id);
            Assert.True(expected.Equals(editor.Stored(editor.A)!.Settings.LocalMasks ?? new()), id);
            Assert.Equal(exposure + 0.01, editor.Exposure, 4);
            Assert.Equal(reason == "ok" ? [] : ["local.masks"], Fields(reply, "clamped_fields"));
            editor.Release(id);
        }
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void MasksTheUserChangedAfterTheReadAreKept() => Run(editor =>
    {
        editor.UserSets(Stack(Layer("a"), Layer("b")));
        editor.Read();
        var users = Stack(Layer("a", 90), Layer("b"), Layer("own"));
        editor.UserSets(users);
        const string fadeA = """[{"id":"a","amount":40}]""";
        for (var i = 1; i <= 2; i++)
        {
            Assert.Equal("changed_since_read", MaskReason(editor.Edit(fadeA, exposure: 0.1)));
            Assert.Equal(users, editor.Masks);
            Assert.Equal(0.1 * i, editor.Exposure, 4);
        }

        // 读过之后同样的修改可以应用；撤销一次就完全回到应用之前。
        editor.Read();
        var before = editor.Window.Settings.Capture();
        Assert.Equal("ok", MaskReason(editor.Edit(fadeA, exposure: 0.1)));
        Assert.Equal(40, editor.Amount("a"));
        editor.Release();
        editor.Undo();
        WpfTestHost.PumpUntil(() => editor.Amount("a") == 90);
        Assert.True(before.SameAs(editor.Window.Settings.Capture()));
        Assert.True(before.SameAs(editor.Stored(editor.A)!.Settings));

        // 助手自己写入的不用再读。
        editor.Read();
        foreach (var amount in new[] { 30, 20 })
        {
            Assert.Equal("ok", MaskReason(editor.Edit($$"""[{"id":"a","amount":{{amount}}}]""")));
            Assert.Equal(amount, editor.Amount("a"));
        }

        // 用户只动了 b：改 a 不受影响，改 b 要先重新读。
        editor.UserSets("b", 80);
        Assert.Equal("ok", MaskReason(editor.Edit("""[{"id":"a","amount":10}]""")));
        Assert.Equal((10, 80), (editor.Amount("a"), editor.Amount("b")));

        // 用户的改动夹在中间，助手自己写过的和刚加的图层也不用重读。
        Assert.Equal("ok", MaskReason(editor.Edit("""[{"id":"a","amount":15},{"id":"glow","kind":"radial"}]""")));
        Assert.Equal("ok", MaskReason(editor.Edit("""[{"id":"glow","amount":60}]""")));
        Assert.Equal((15, 60), (editor.Amount("a"), editor.Amount("glow")));
        Assert.Equal("changed_since_read", MaskReason(editor.Edit("""[{"id":"b","amount":5}]""")));
        Assert.Equal(80, editor.Amount("b"));

        // 用户删掉的图层，助手改过别的图层之后也不能加回来。
        editor.UserSets(new LocalMaskStackSettings(editor.Masks.Layers.Where(l => l.Id != "b")));
        Assert.Equal("ok", MaskReason(editor.Edit("""[{"id":"a","amount":12}]""")));
        Assert.Equal("changed_since_read", MaskReason(editor.Edit("""[{"id":"b","kind":"radial"}]""")));
        Assert.DoesNotContain(editor.Masks.Layers, l => l.Id == "b");

        // 接管结束后蒙版要重新读。
        editor.Release();
        Assert.Equal("changed_since_read", MaskReason(editor.Edit(fadeA)));
        Assert.Equal(12, editor.Amount("a"));
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void ProposalIsMergedIntoTheMasksHeldNow() => Run(editor =>
    {
        var window = editor.Window;
        window.SetAssistantSidebarVisible(true);
        editor.UserSets(Stack(Layer("a"), Layer("b")));
        var masksOnly = new Dictionary<string, object?> { ["local.masks"] = Json("""[{"id":"a","amount":40}]""") };
        var both = new Dictionary<string, object?>(masksOnly) { ["light.exposure"] = 0.3 };

        // 方案改 a，用户之后改了 b：两边都在，试看和应用后的结果一样。
        editor.Plan(true, both);
        editor.UserSets("b", 70);
        Assert.DoesNotContain(Loc.Text("照片蒙版已更改，应用时将跳过蒙版部分。"), editor.Card);
        var preview = window.ResolveActiveAssistantPreviewSettings()!.LocalMasks;
        Assert.Equal([40, 70], preview.Layers.Select(l => l.Amount));
        var before = window.Settings.Capture();
        window.ApplyZeroWriteProposal();
        Assert.Equal(preview, editor.Masks);
        Assert.Equal("", editor.Notice);
        Assert.Contains(Loc.Text("修改 1 个蒙版"), editor.Card);
        window.UndoLastAssistantEdit();
        Assert.True(before.SameAs(window.Settings.Capture()));

        // 用户改的正是 a：蒙版部分不应用，应用前后都说明。
        editor.Plan(true, both);
        editor.UserSets("a", 55);
        Assert.Contains(Loc.Text("照片蒙版已更改，应用时将跳过蒙版部分。"), editor.Card);
        Assert.Equal([55, 70], window.ResolveActiveAssistantPreviewSettings()!.LocalMasks.Layers.Select(l => l.Amount));
        window.ApplyZeroWriteProposal();
        Assert.Equal(Loc.Text("蒙版在生成建议后已被修改，已应用其他调整并保留当前蒙版。"), editor.Notice);
        Assert.Equal((55, 0.3), (editor.Amount("a"), editor.Exposure));

        editor.Plan(true, masksOnly);
        editor.UserSets("a", 60);
        window.ApplyZeroWriteProposal();
        Assert.Equal(Loc.Text("蒙版在生成建议后已被修改，已保留当前蒙版。"), editor.Notice);
        Assert.Equal(("", 60), (editor.Card, editor.Amount("a")));

        // 不经试看直接写入时一样。
        editor.Plan(false, both, () => editor.UserSets("b", 75));
        Assert.Equal((40, 75), (editor.Amount("a"), editor.Amount("b")));
        Assert.Equal("", editor.Notice);
        editor.Plan(false, new(both) { ["local.masks"] = Json("""[{"id":"a","amount":20}]""") }, () => editor.UserSets("a", 65));
        Assert.Equal(65, editor.Amount("a"));
        Assert.Equal(Loc.Text("蒙版在生成建议后已被修改，已应用其他调整并保留当前蒙版。"), editor.Notice);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void WhatAnotherProcessSavedBeforeTheEditIsNotLost() => Run(editor =>
    {
        editor.Window.StopExternalStoreWatcherForTests();
        editor.UserSets(Stack(Layer("a"), Layer("b")));
        editor.Read();
        editor.Controller.AutoTakeoverDecisionForTesting = null;
        editor.WhenAsked(prompt =>
        {
            editor.SaveInOtherProcess(Stack(Layer("a", 65), Layer("b")));
            var waited = Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => waited.ElapsedMilliseconds >= 100);
            Editor.Allow(prompt);
        });
        const string fadeB = """[{"id":"b","amount":40}]""";
        const string fadeA = """[{"id":"a","amount":5}]""";
        var reply = editor.Edit(fadeB, exposure: 0.1);
        Assert.Equal("busy", Reason(reply));
        Assert.Equal(Loc.Text(NotApplied), editor.Status);
        Assert.Equal(65, editor.Amount("a"));
        // 什么都没写成，刚开始的接管也放开；同意过的会话再来时不用再问，但要重新读。
        Assert.False(editor.Window.IsAgentTakeoverLocked);
        Assert.Equal("changed_since_read", MaskReason(editor.Edit(fadeA)));
        editor.Read();
        Assert.Equal("ok", MaskReason(editor.Edit(fadeB, exposure: 0.1)));
        Assert.Equal([65, 40], editor.Stored(editor.A)!.Settings.LocalMasks!.Layers.Select(l => l.Amount));
        Assert.Equal([65, 40], editor.Masks.Layers.Select(l => l.Amount));

        // 没写成的那次不留下快照；恢复回到的是别的进程保存的那一份。
        Assert.Single(editor.Window.EditStoreInstance!.ListSnapshots(editor.A, EditSnapshotRendition.Sdr).Snapshots);
        editor.Release();
        editor.Window.RestoreBeforeAgentEdit();
        Assert.Equal([65, 100], editor.Masks.Layers.Select(l => l.Amount));

        // 文件监视先一步接过来时，不经 busy 直接合并到外部保存的版本上，外部改过的图层仍受保护。
        editor.Read();
        editor.WhenAsked(prompt =>
        {
            editor.SaveInOtherProcess(Stack(Layer("a", 55), Layer("b")));
            editor.Window.HandleExternalEditsFileChangeForTests();
            Editor.Allow(prompt);
        });
        Assert.Equal("ok", MaskReason(editor.Edit(fadeB, exposure: 0.1, session: "reloaded")));
        Assert.Equal("changed_since_read", MaskReason(editor.Edit(fadeA, session: "reloaded")));
        Assert.Equal([55, 40], editor.Stored(editor.A)!.Settings.LocalMasks!.Layers.Select(l => l.Amount));
        Assert.Equal([55, 40], editor.Masks.Layers.Select(l => l.Amount));
        editor.Release("reloaded");
        editor.Window.RestoreBeforeAgentEdit();
        Assert.Equal([55, 100], editor.Masks.Layers.Select(l => l.Amount));
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void EveryOutcomeIsSaidInTheLanguageOfTheApp() => Run(editor =>
    {
        editor.UserSets(Stack(Layer("a")));
        const string fade = """[{"id":"a","amount":40}]""";
        foreach (var language in new[] { "zh-Hans", "en", "ja" })
        {
            Loc.Initialize(language);
            string Said(string key)
            {
                if (language != "zh-Hans") Assert.NotEqual(key, Loc.Text(key));
                return Loc.Text(key);
            }
            void Expect(JsonElement reply, string step, string? status, string[] fields)
            {
                editor.Settle(); // 写入后的重绘不能把说明盖掉
                Assert.Equal(step, editor.LastStep);
                Assert.Equal(fields, editor.Controller.Steps[^1].ChangedFields);
                if (status != null) Assert.Equal(status, editor.Status);
                if (!reply.TryGetProperty("result", out var result)) return;
                Assert.True(result.GetProperty("ok").GetBoolean() && result.GetProperty("applied").GetBoolean());
                Assert.Equal(fields, Fields(reply, "applied_fields"));
            }

            // 没读过蒙版，点名已有图层会被拒绝。
            Expect(editor.Edit(exposure: 0.1, note: "Brighten"), "Brighten", null, ["light.exposure"]);
            Expect(editor.Edit(exposure: 0.1), Said("已应用"), null, ["light.exposure"]);
            Expect(editor.Edit(fade, exposure: 0.1, note: "Fade"), Said(NotRead), Said(NotRead), ["light.exposure"]);
            Expect(editor.Edit(fade, note: "Fade"), Said(NotRead), Said(NotRead), []);
            Expect(editor.Edit(exposure: 0), Said("未变化"), Said("未变化"), []);
            Expect(editor.Edit(exposure: 0, note: "Look"), "Look", Said("未变化"), []);
            var jump = editor.Edit(exposure: 3, note: "Jump");
            Assert.Equal("jump_confirmation_required", Reason(jump));
            Expect(jump, Said(NotApplied), Said(NotApplied), []);
            editor.Release();
        }

        void Refused(string session, string reason, int newSteps, string status)
        {
            var steps = editor.Controller.Steps.Count;
            editor.Window.SetStatusForTests("x");
            Assert.Equal(reason, Reason(editor.Edit(exposure: 0.1, session: session)));
            Assert.Equal((steps + newSteps, status), (editor.Controller.Steps.Count, editor.Status));
        }
        // 编辑器正忙，还没问就拒绝：只在状态栏说。
        editor.Window.ForegroundBusy = true;
        Refused("busy", "busy", 0, Loc.Text(NotApplied));
        editor.Window.ForegroundBusy = false;
        // 用户自己拒绝了接管：不用再告诉他没有应用。没人回答时他可能不知道，要说。
        editor.Controller.AutoTakeoverDecisionForTesting = null;
        editor.WhenAsked(prompt => prompt.Close());
        Refused("denied", "user_revoked", 0, "x");
        editor.Controller.ConfirmationTimeoutSeconds = 0.3;
        Refused("nobody", "user_revoked", 1, Loc.Text(NotApplied));
        Assert.Equal(Loc.Text(NotApplied), editor.LastStep);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void HdrRefusesMasksAndSaysSoBeforeAndAfterApplying() => Run(editor =>
    {
        var window = editor.Window;
        window.SetAssistantSidebarVisible(true);
        editor.UserSets(Stack(Layer("a")));
        window.Settings.SetHDRMode(true, sourceIsHDR: true, cameraRaw: true);
        window.MarkEditedForTests();
        Assert.True(window.SaveEditsForTests());
        const string fade = """[{"id":"a","amount":40}]""";

        editor.Read();
        var reply = editor.Edit(fade, exposure: 0.1);
        Assert.Equal("hdr_unsupported", MaskReason(reply));
        Assert.Equal(["local.masks"], Fields(reply, "clamped_fields"));
        Assert.Equal((Loc.Text(Hdr), Loc.Text(Hdr)), (editor.LastStep, editor.Status));
        editor.Release();
        Assert.Equal("hdr_unsupported", MaskReason(editor.Edit(fade))); // 没读过也一样：重新读了还是不能改
        editor.Release();

        void Sdr(bool on)
        {
            window.Settings.SetHDRMode(!on, sourceIsHDR: true, cameraRaw: true);
            window.MarkEditedForTests();
            Assert.True(window.SaveEditsForTests());
            window.RefreshAssistantPanel();
        }
        foreach (var exposure in new double?[] { 0.3, null })
        {
            Sdr(true);
            var changes = new Dictionary<string, object?> { ["local.masks"] = Json(fade) };
            if (exposure != null) changes["light.exposure"] = exposure;
            editor.Plan(true, changes);
            Assert.DoesNotContain(Loc.Text(Hdr), editor.Card);
            Sdr(false);
            Assert.Contains(Loc.Text(Hdr), editor.Card);
            Assert.Equal(100, window.ResolveActiveAssistantPreviewSettings()!.LocalMasks.Layers[0].Amount);
            window.ApplyZeroWriteProposal();
            Assert.Equal(Loc.Text(Hdr), editor.Notice);
            Assert.Equal(Loc.Text(Hdr), editor.Status);
            Assert.Equal(exposure != null, editor.Card.Contains(Loc.Text("暗房助手方案已应用")));
            Assert.Equal(100, editor.Amount("a"));
        }
    }, raw: true);

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void RestoreGoesBackToThisTakeoverOnThisPhoto() => Run(editor =>
    {
        var window = editor.Window;
        string? BaselineId() => editor.Read().GetProperty("baseline_snapshot_id").GetString();
        editor.UserSets(Stack(Layer("a")));
        editor.Edit(exposure: 0.1);
        var first = BaselineId();
        Assert.NotNull(first);
        editor.Release();
        Assert.Null(BaselineId());

        // 同一个会话再来一次：用户在两次之间的改动不能被恢复掉。
        editor.UserSets("a", 33);
        var painted = window.Settings.Capture();
        editor.Edit(exposure: 0.1);
        Assert.NotEqual(first, BaselineId());
        editor.Release();
        window.RestoreBeforeAgentEdit();
        Assert.Equal(33, editor.Amount("a"));
        Assert.True(painted.SameAs(window.Settings.Capture()));

        // 换到 B：恢复用 B 自己的基准；回到 A 时，B 的横幅不能动 A。
        editor.Edit(exposure: 0.1);
        editor.Release();
        editor.Open(editor.B);
        editor.UserSets(Stack(Layer("b", 44)));
        var onB = window.Settings.Capture();
        editor.Read();
        editor.Edit(exposure: 0.7);
        editor.Release();
        string? Banner() => window.RecentAgentEditBanner.Visibility != Visibility.Visible ? null
            : string.Join("|", WpfTestHost.Descendants<TextBlock>(window.RecentAgentEditBanner).Select(t => t.Text));
        Assert.Contains(Loc.Text("已应用"), Banner());
        editor.Open(editor.A);
        Assert.Null(Banner()); // 在这张照片上点恢复不会有反应，横幅也不显示
        var onA = window.Settings.Capture();
        window.RestoreBeforeAgentEdit();
        Assert.True(onA.SameAs(window.Settings.Capture()));
        editor.Open(editor.B);
        Assert.NotNull(Banner());
        window.RestoreBeforeAgentEdit();
        Assert.True(onB.SameAs(window.Settings.Capture()));
        Assert.True(onA.SameAs(editor.Stored(editor.A)!.Settings));
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void TheAgentCanOnlyUndoWhatItWroteInThisTakeover() => Run(editor =>
    {
        bool Undone(object session) => editor.Call("undo", session).GetProperty("result").GetProperty("undone").GetBoolean();
        var (own, other, unnamed) = (new { session_id = "s" }, new { session_id = "stranger" }, new { });
        editor.UserSets(Stack(Layer("a")));
        foreach (object session in new object[] { own, other, unnamed }) Assert.False(Undone(session));

        editor.Edit(exposure: 0.1);
        editor.Edit(exposure: 0.2);
        Assert.False(Undone(other));
        Assert.True(Undone(own));
        Assert.Equal(0.1, editor.Exposure);
        Assert.True(Undone(unnamed));
        Assert.Equal(0, editor.Exposure);
        Assert.False(Undone(own)); // 再往前是用户画的
        Assert.Equal(["a"], editor.Masks.Layers.Select(l => l.Id));

        // 接管结束，或者换了照片，都不能再撤。
        editor.Edit(exposure: 0.1);
        editor.Release();
        Assert.False(Undone(own));
        Assert.Equal(0.1, editor.Exposure);
        editor.Open(editor.B);
        editor.UserSets(Stack(Layer("b")));
        Assert.False(Undone(own));
        Assert.Equal(["b"], editor.Masks.Layers.Select(l => l.Id));

        // 撤掉自己改过的蒙版后，不用重读也能接着改这一层；用户在中间改过的另一层仍要拒绝。
        editor.Open(editor.A);
        editor.UserSets(Stack(Layer("a"), Layer("b")));
        editor.Read();
        editor.UserSets("b", 70);
        Assert.Equal("ok", MaskReason(editor.Edit("""[{"id":"a","amount":40},{"id":"glow","kind":"radial"}]""")));
        Assert.True(Undone(own));
        Assert.Equal([100, 70], editor.Masks.Layers.Select(l => l.Amount));
        Assert.Equal("changed_since_read", MaskReason(editor.Edit("""[{"id":"b","amount":50}]""")));
        Assert.Equal("ok", MaskReason(editor.Edit("""[{"id":"a","amount":25}]""")));
        Assert.Equal("ok", MaskReason(editor.Edit("""[{"id":"glow","kind":"radial"}]""")));
        Assert.Equal([25, 70, 100], editor.Masks.Layers.Select(l => l.Amount));
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void UnfinishedStrokeIsKeptAndTheCanvasIsLockedMeanwhile() => Run(editor =>
    {
        var window = editor.Window;
        var canvas = window.ResultCanvas;
        Point At(double x, double y) => new(canvas.ImageBounds.X + canvas.ImageBounds.Width * x, canvas.ImageBounds.Y + canvas.ImageBounds.Height * y);
        void Drag(double y)
        {
            Assert.True(canvas.HandleLocalDown(At(0.2, y)));
            for (var i = 1; i <= 8; i++) canvas.HandleLocalMove(At(0.2 + 0.05 * i, y));
            Assert.True(canvas.LocalDragActive);
        }
        int Strokes() => editor.Masks.Layers.Sum(l => l.Components.Sum(c => c.Brush?.Strokes.Count ?? 0));

        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.Brush);
        editor.Settle();
        var brush = editor.Masks.Layers.Single().Id;
        editor.Read();
        Drag(0.3);
        Assert.Equal("ok", MaskReason(editor.Edit("""[{"id":"glow","kind":"radial"}]""")));
        Assert.Equal(1, Strokes());
        Assert.False(canvas.LocalDragActive);
        Assert.False(canvas.HandleLocalUp(At(0.6, 0.3)));
        Assert.Equal([brush, "glow"], editor.Masks.Layers.Select(l => l.Id));

        // 接管期间画布上不能开始新的一笔，蒙版面板也不能用。
        Assert.True(window.IsAgentTakeoverLocked);
        Assert.False(canvas.HandleLocalDown(At(0.2, 0.6)));
        Assert.False(window.MaskEditor.IsEnabled);
        Assert.True(window.ZoomButton.IsEnabled && window.CompareButton.IsEnabled);
        // 用户刚画过这一层：没有重新读之前不能改它。
        Assert.Equal("changed_since_read", MaskReason(editor.Edit($$"""[{"id":"{{brush}}","amount":10}]""")));
        editor.Release();
        Assert.True(window.MaskEditor.IsEnabled);

        // 笔触和助手的修改各是一步。
        editor.Undo();
        WpfTestHost.PumpUntil(() => editor.Masks.Layers.Count == 1);
        Assert.Equal(1, Strokes());
        editor.Undo();
        WpfTestHost.PumpUntil(() => Strokes() == 0);
        Assert.Equal(brush, editor.Masks.Layers.Single().Id);

        // 弹确认、同一会话再次接管，以及内置助手开始时，都先收尾。
        editor.Controller.AutoTakeoverDecisionForTesting = null;
        editor.WhenAsked(Editor.Allow);
        Drag(0.4);
        editor.Edit(exposure: 0.1, session: "asked");
        Assert.Equal(1, Strokes());
        editor.Release("asked");
        Drag(0.5);
        editor.Edit(exposure: 0.1, session: "asked");
        Assert.Equal(2, Strokes());
        editor.Release("asked");
        Drag(0.6);
        editor.Plan(true, new() { ["light.exposure"] = 0.1 });
        Assert.Equal(3, Strokes());

        // 渐变手柄拖到一半时，设置里已经是试看位置，同样按现在的位置收尾。
        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.LinearGradient);
        editor.Settle();
        LocalMaskLinearParams Gradient() => editor.Masks.Layers.SelectMany(l => l.Components).Single(c => c.Linear != null).Linear!;
        var start = Gradient();
        Drag(0.8);
        var dragged = Gradient();
        Assert.NotEqual(start, dragged);
        editor.Edit(exposure: 0.1, session: "asked");
        Assert.Equal(dragged, Gradient());
        editor.Release("asked");
        editor.Undo();
        WpfTestHost.PumpUntil(() => editor.Exposure == 0.2);
        Assert.Equal(dragged, Gradient());
        editor.Undo();
        WpfTestHost.PumpUntil(() => Gradient().Equals(start));

        // 范围吸管在接管期间停用，放开后还在。
        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.LuminanceRange);
        editor.Settle();
        var pick = WpfTestHost.Descendants<ToggleButton>(window.MaskEditor).First(b => b.IsVisible && b.Content is string text && text == Loc.Text("吸管取样"));
        pick.IsChecked = true;
        WpfTestHost.Click(pick);
        Assert.True(canvas.MaskRangeEyedropperEnabled);
        editor.Edit(exposure: 0.1, session: "asked");
        Assert.False(canvas.MaskRangeEyedropperEnabled || window.MaskEditor.IsEnabled);
        Assert.False(canvas.HandleLocalDown(At(0.5, 0.5)));
        editor.Release("asked");
        Assert.True(canvas.MaskRangeEyedropperEnabled);

        // 污点修复也一样：没画完的留下，接管期间不能加新的。
        window.ToggleSpotHealShortcut();
        editor.Settle();
        Drag(0.5);
        editor.Edit(exposure: 0.1, session: "asked");
        Assert.Single(window.Settings.SpotHeal.Items);
        Assert.False(canvas.HandleLocalDown(At(0.7, 0.7)));
        Assert.False(window.SpotHealEditor.IsEnabled);
        editor.Release("asked");
        editor.Undo();
        WpfTestHost.PumpUntil(() => editor.Exposure == 0.3);
        Assert.Single(window.Settings.SpotHeal.Items);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void PickersOnTheCanvasWaitAndTheirDragIsKept() => Run(editor =>
    {
        var window = editor.Window;
        var canvas = window.ResultCanvas;
        (string Id, EditorAdjustmentTool Tool, FrameworkElement Panel, Func<bool> Active)[] pickers =
        [
            ("wb.eyedropper", EditorAdjustmentTool.WhiteBalance, window.WhiteBalanceEditor, () => canvas.WbProbeEnabled),
            ("pointColor.eyedropper", EditorAdjustmentTool.PointColor, window.PointColorEditor, () => canvas.PointColorProbeEnabled),
            ("curve.target", EditorAdjustmentTool.ToneCurve, window.CurveEditor, () => canvas.HslTargetEnabled),
            ("hsl.target", EditorAdjustmentTool.Hsl, window.HslEditor, () => canvas.HslTargetEnabled),
        ];
        foreach (var (id, tool, panel, active) in pickers)
        {
            window.SelectToolForTests(tool);
            editor.Settle();
            var toggle = WpfTestHost.Descendants<ToggleButton>(panel).Single(b => AutomationProperties.GetAutomationId(b) == id);
            toggle.IsChecked = true;
            WpfTestHost.Click(toggle);
            Assert.True(active(), id);
            editor.Edit(exposure: 0.1);
            Assert.False(active(), id);
            editor.Release();
            Assert.True(active(), id);
        }

        // 目标调整拖到一半：收成用户自己的一步，之后的移动不再改照片。
        editor.Settle();
        window.BeginHslTargetForTests(new Point(0.5, 0.5));
        WpfTestHost.PumpUntil(() => !window.SchedulerBusy);
        window.MoveHslTargetForTests(20);
        var dragged = window.Settings.Hsl;
        Assert.False(dragged.IsIdentity);
        editor.Edit(exposure: 0.1);
        window.MoveHslTargetForTests(40);
        Assert.Equal((dragged, 0.5), (window.Settings.Hsl, editor.Exposure));
        editor.Release();
        editor.Undo();
        WpfTestHost.PumpUntil(() => editor.Exposure == 0.4);
        Assert.Equal(dragged, window.Settings.Hsl);
        editor.Undo();
        WpfTestHost.PumpUntil(() => window.Settings.Hsl.IsIdentity);
        Assert.Equal(0.4, editor.Exposure);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void ClosingTheSidebarShowsTheStoredPhotoAndKeepsTheCard() => Run(editor =>
    {
        var window = editor.Window;
        window.SetAssistantSidebarVisible(true);
        editor.Plan(true, new() { ["light.exposure"] = 0.3 });
        Assert.Equal(0.3, editor.ShownExposure());
        WpfTestHost.Click(window.AssistantToggleButton);
        Assert.False(window.IsAssistantSidebarVisible);
        Assert.False(editor.Controller.IsAssistantPreviewActive);
        Assert.Equal(0, editor.ShownExposure());

        WpfTestHost.Click(window.AssistantToggleButton);
        Assert.Contains("light.exposure", editor.Card);
        Assert.Equal(0.3, editor.ShownExposure());
        window.ApplyZeroWriteProposal();
        Assert.Equal((0.3, 0.3), (editor.Exposure, editor.ShownExposure()));

        // 侧栏关着时完成的方案，打开侧栏才试看。
        window.SetAssistantSidebarVisible(false);
        editor.Plan(true, new() { ["light.exposure"] = 0.5 });
        Assert.Equal(0.3, editor.ShownExposure());
        window.SetAssistantSidebarVisible(true);
        Assert.Equal(0.8, editor.ShownExposure());

        // 再次运行时上一个方案的卡片没了，画面也回到照片本身。
        editor.Plan(true, new() { ["light.exposure"] = 0.1 }, () =>
        {
            Assert.Equal(("", 0.3), (editor.Card, editor.ShownExposure()));
        });
        Assert.Equal(0.4, editor.ShownExposure());
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void QuarterTurnsGoRoundThroughTheWindow() => Run(editor =>
    {
        int Turn(double turns)
        {
            var reply = editor.Call("apply_edits", new { session_id = "s", changes = new Dictionary<string, object?> { ["geometry.quarter_turns"] = turns } });
            Assert.Empty(Fields(reply, "clamped_fields"));
            Assert.Equal(["geometry.quarter_turns"], Fields(reply, "applied_fields"));
            return editor.Window.Settings.Geometry.QuarterTurns;
        }
        Assert.Equal([3, 0, 1], new double[] { -1, 1, 5 }.Select(Turn));
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void DarkroomAssistantRestoreConflictStopCardAndUndoNameFollowAppLanguage() => Run(editor =>
    {
        var window = editor.Window;
        Loc.Initialize("zh-Hans");
        try
        {
            // 1. 恢复冲突（裁剪草稿未完成或原文件在磁盘上被替换）：不能谎报“已恢复到接管前基线。”，横幅继续保留。
            editor.Edit(exposure: 0.4);
            editor.Release();
            Assert.Equal(Visibility.Visible, window.RecentAgentEditBanner.Visibility);

            window.BeginTransformForTests(TransformTool.Geometry);
            window.RestoreBeforeAgentEdit();
            Assert.NotEqual(Loc.Text("已恢复到接管前基线。"), editor.Status);
            Assert.Equal(Visibility.Visible, window.RecentAgentEditBanner.Visibility);
            Assert.Equal(0.4, editor.Exposure);
            window.CancelTransformDraftForTests();

            // 别的进程刚改过 edits.db（存档冲突）：不能谎报“已恢复到接管前基线。”，也不能丢掉外部写入或关掉横幅。
            window.StopExternalStoreWatcherForTests();
            editor.SaveInOtherProcess(Stack(Layer("foreign", 70)));
            window.RestoreBeforeAgentEdit();
            Assert.NotEqual(Loc.Text("已恢复到接管前基线。"), editor.Status);
            Assert.Equal(Loc.Text("此操作已过期，请重新操作。"), editor.Status);
            Assert.Equal(Visibility.Visible, window.RecentAgentEditBanner.Visibility);
            Assert.Equal("foreign", editor.Stored(editor.A)!.Settings.LocalMasks!.Layers.Single().Id);

            var originalWriteTime = File.GetLastWriteTimeUtc(editor.A);
            File.SetLastWriteTimeUtc(editor.A, originalWriteTime.AddMinutes(2));
            try
            {
                window.RestoreBeforeAgentEdit();
                Assert.NotEqual(Loc.Text("已恢复到接管前基线。"), editor.Status);
                Assert.Equal(Loc.Text("原始文件已被替换，请重新选择照片。"), editor.Status);
                Assert.Equal(Visibility.Visible, window.RecentAgentEditBanner.Visibility);
                Assert.Equal(0.4, editor.Exposure);
            }
            finally
            {
                File.SetLastWriteTimeUtc(editor.A, originalWriteTime);
            }

            // 重新读取外部存档后，恢复基线才能真正写入并撤下横幅。
            window.HandleExternalEditsFileChangeForTests();
            editor.Settle();
            Assert.Equal("foreign", editor.Masks.Layers.Single().Id);
            window.RestoreBeforeAgentEdit();
            Assert.Equal(0, editor.Exposure);
            Assert.Empty(editor.Masks.Layers);
            Assert.NotEqual(Visibility.Visible, window.RecentAgentEditBanner.Visibility);
            Assert.Equal(Loc.Text("已恢复到接管前基线。"), editor.Status);

            // 2. 停止接管后试看结束，方案卡片不再自称“零写入实时预览方案（尚未写入数据库）”，重开侧栏也不偷开已停止的试看。
            window.SetAssistantSidebarVisible(true);
            Assert.True(editor.Plan(true, new() { ["light.exposure"] = 0.35 })!.Succeeded);
            Assert.True(editor.Controller.IsAssistantPreviewActive);
            Assert.Contains(Loc.Text("零写入实时预览方案（尚未写入数据库）"), editor.Card);
            Assert.Equal(0.35, editor.ShownExposure());

            editor.Call("stop");
            Assert.False(editor.Controller.IsAssistantPreviewActive);
            Assert.Equal(0, editor.ShownExposure());
            Assert.Contains("light.exposure: 0.35", editor.Card);
            Assert.DoesNotContain(Loc.Text("零写入实时预览方案（尚未写入数据库）"), editor.Card);
            window.SetAssistantSidebarVisible(false);
            window.SetAssistantSidebarVisible(true);
            Assert.False(editor.Controller.IsAssistantPreviewActive);
            Assert.Equal(0, editor.ShownExposure());

            // 3. 应用方案后的撤销步使用当前应用语言，不再写英文“Darkroom Assistant Proposal”。
            window.ApplyZeroWriteProposal();
            Assert.Equal(0.35, editor.Exposure);
            var zhStepName = window.TransferSessionForTests.Transactions[^1].Parts.Single().DisplayName;
            Assert.NotEqual("Darkroom Assistant Proposal", zhStepName);
            Assert.Equal(Loc.Text("暗房助手"), zhStepName);

            Loc.Initialize("de");
            Assert.True(editor.Plan(true, new() { ["light.exposure"] = 0.15 })!.Succeeded);
            window.ApplyZeroWriteProposal();
            var deStepName = window.TransferSessionForTests.Transactions[^1].Parts.Single().DisplayName;
            Assert.NotEqual("Darkroom Assistant Proposal", deStepName);
            Assert.Equal(Loc.Text("暗房助手"), deStepName);
        }
        finally
        {
            Loc.Initialize("zh-Hans");
        }
    });

    [StaTheory]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    [InlineData(true)]
    [InlineData(false)]
    public void ARequestTooLongForTheSourceNoteIsStillApplied(bool preview) => Run(editor =>
    {
        var window = editor.Window;
        var goal = string.Concat(Enumerable.Repeat("亮一点🙂", 200)); // 800 个字符
        window.SetAssistantSidebarVisible(true);
        Assert.True(editor.Plan(preview, new() { ["light.exposure"] = 0.3 }, goal: goal)?.Succeeded, window.LastAssistantErrorForTests);
        if (preview) window.ApplyZeroWriteProposal();
        Assert.Equal(0.3, editor.Exposure);
        Assert.Contains(Loc.Text("暗房助手方案已应用"), editor.Card);
        var note = window.EditStoreInstance!.ReadProvenance(editor.A).SourceNote;
        Assert.NotEmpty(note);
        Assert.StartsWith(note, goal, StringComparison.Ordinal);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void RestoringAnUneditedRawBringsBackTheSettingsItOpenedWith() => Run(editor =>
    {
        var window = editor.Window;
        Assert.Null(editor.Stored(editor.A));
        var opened = window.Settings.Capture();
        Assert.False(window.Settings.CaptureSharpening.IsLegacyV4Default); // 新打开的 RAW 用设置里的默认锐化

        editor.Edit(exposure: 0.4);
        editor.Release();
        window.RestoreBeforeAgentEdit();
        editor.Settle();
        Assert.Equal(Loc.Text("已恢复到接管前基线。"), editor.Status);
        Assert.Equal(opened.Restore().CaptureSharpening, window.Settings.CaptureSharpening);
        Assert.True(opened.SameAs(window.Settings.Capture()));
        Assert.True(opened.SameAs(editor.Stored(editor.A)!.Settings));
    }, raw: true);

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void RestoringAfterTheBaselineWasDeletedSaysSo() => Run(editor =>
    {
        var window = editor.Window;
        editor.Edit(exposure: 0.4);
        editor.Release();
        var baseline = window.AgentController.RecentAgentEditBanner!.SnapshotId;
        Assert.True(window.DeleteEditSnapshot(window.EditStoreInstance!.GetSnapshot(baseline)!));

        window.RestoreBeforeAgentEdit();
        Assert.Equal(Loc.Text("未找到此快照，可能已被删除。"), editor.Status);
        Assert.NotEqual(Visibility.Visible, window.RecentAgentEditBanner.Visibility);
        Assert.Equal(0.4, editor.Exposure);
    });
}
