using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Pipes;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using RawLab.Windows;
using RawLab.Windows.Agent;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class AgentIpcWireTests
{
    private static string FindRepoRoot()
    {
        var dir = AppContext.BaseDirectory;
        while (!string.IsNullOrEmpty(dir))
        {
            if (File.Exists(Path.Combine(dir, "Shared", "fixtures", "agent-ipc-v1.json")))
                return dir;
            dir = Path.GetDirectoryName(dir);
        }
        throw new DirectoryNotFoundException("Could not locate repo root.");
    }

    [Fact]
    [Trait("Category", "Model")]
    public void WireContractMatchesIpcFixtureAndPythonClientRequirements()
    {
        var repoRoot = FindRepoRoot();
        using var ipcDoc = JsonDocument.Parse(File.ReadAllText(Path.Combine(repoRoot, "Shared", "fixtures", "agent-ipc-v1.json")));
        var discRequired = ipcDoc.RootElement.GetProperty("discovery_schema").GetProperty("required_keys")
            .EnumerateArray().Select(e => e.GetString()!).ToList();

        var rec = new AgentDiscoveryRecord
        {
            Version = 1,
            Pid = 12345,
            Endpoint = @"\\.\pipe\RawLab-Agent-v1-12345-win-test",
            Token = new string('a', 43),
            WindowId = "win-test",
            ActivePhotoPath = null,
            StartedAtMs = 1765800000000
        };
        var parsedDisc = JsonDocument.Parse(JsonSerializer.Serialize(rec)).RootElement;
        foreach (var k in discRequired)
            Assert.True(parsedDisc.TryGetProperty(k, out _), $"Discovery JSON missing required key '{k}'");
        Assert.Equal(JsonValueKind.Null, parsedDisc.GetProperty("active_photo_path").ValueKind);

        var errMap = ipcDoc.RootElement.GetProperty("authorization").GetProperty("error_codes");
        Assert.Equal((int)AgentIpcErrorCode.UserRevoked, errMap.GetProperty("user_revoked").GetInt32());
        Assert.Equal((int)AgentIpcErrorCode.PermissionDenied, errMap.GetProperty("permission_denied").GetInt32());
        Assert.Equal((int)AgentIpcErrorCode.Unsupported, errMap.GetProperty("unsupported").GetInt32());
        Assert.Equal((int)AgentIpcErrorCode.JumpConfirmationRequired, errMap.GetProperty("jump_confirmation_required").GetInt32());
        Assert.Equal((int)AgentIpcErrorCode.UserDeclinedJump, errMap.GetProperty("user_declined_jump").GetInt32());
        Assert.Equal((int)AgentIpcErrorCode.Busy, errMap.GetProperty("busy").GetInt32());

        Assert.Equal("user_revoked", AgentIpcErrorCode.UserRevoked.ToReason());
        Assert.Equal("permission_denied", AgentIpcErrorCode.PermissionDenied.ToReason());
        Assert.Equal("unsupported", AgentIpcErrorCode.Unsupported.ToReason());
        Assert.Equal("jump_confirmation_required", AgentIpcErrorCode.JumpConfirmationRequired.ToReason());
        Assert.Equal("user_declined_jump", AgentIpcErrorCode.UserDeclinedJump.ToReason());
        Assert.Equal("busy", AgentIpcErrorCode.Busy.ToReason());

        var scopes = new AgentScopesMetrics(
            640, 480, 0.51, 0.1, 0.5, 0.9, 0.8, 0.4, 0.3, 0.3, 0.6, 28, 46, 1.02, 0.98, "balanced",
            [10, 20, 40], new AgentSkinAnchorMetrics(true, 34.0, 58.0, true, "skin", HueDeg: 22.5, Luma: 0.58),
            [], 5, 20, 50, 20, 5);
        var scopeDict = scopes.ToDictionary();
        Assert.True(scopeDict.ContainsKey("luma_mean"));
        Assert.True(scopeDict.ContainsKey("shadow_clip_pct"));
        Assert.True(scopeDict.ContainsKey("mean_sat_pct"));
        Assert.True(scopeDict.ContainsKey("p95_sat_pct"));
        Assert.True(scopeDict.ContainsKey("dynamic_spread"));
        Assert.False(scopeDict.ContainsKey("mean_luma_0_1"));
        Assert.False(scopeDict.ContainsKey("shadow_crush_pct"));
        var skinDict = Assert.IsType<Dictionary<string, object?>>(scopeDict["skin_anchor"]);
        Assert.Equal(22.5, Convert.ToDouble(skinDict["hue_deg"]), 1);
        Assert.Equal(0.58, Convert.ToDouble(skinDict["luma"]), 2);

        var adj = new Adjustments();
        var radial = new LocalMaskRadialParams(new LocalMaskPoint(0.37, 0.41), 0.19, 0.24, 15.0, 62.0, 50.0);
        // 模型测试先于原生库编译运行：组件带好编号，列出蒙版时就不用找核心补号。
        adj.LocalMasks = new LocalMaskStackSettings([
            new LocalMaskLayer("m1", "Subject", true, false, 100.0,
                [new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, op: LocalMaskOp.Add, radial: radial, id: "m1-c1")],
                new LocalMaskAdjustments(ExposureEv: 0.45))
        ]);
        var prov = new EditProvenance(EditSourceKind.AgentAssistant, "Geometry test", 1765800001200);
        var state = AgentV25ParameterMapper.SnapshotState(
            adj, null, @"C:\Fixtures\Sample.dng", "win-01", isRaw: true,
            processingVersion: 4, provenance: prov, activeSessionId: "sess-1", baselineSnapshotId: "snap-1", takeoverLocked: true);
        Assert.Equal(4, state["processing_version"]);
        Assert.Equal(25, state["schema_version"]);
        Assert.Equal("v25", state["state_protocol"]);
        Assert.Equal("sess-1", state["active_session_id"]);
        Assert.Equal("snap-1", state["baseline_snapshot_id"]);
        Assert.NotNull(state["provenance"]);
        var uiState = Assert.IsType<Dictionary<string, object?>>(state["state_ui"]);
        Assert.NotNull(uiState["local.masks"]);
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void MainWindow_LiveNamedPipeIpcMatchesAllWireContractsAndZeroWriteMaskGeometry()
    {
        var repoRoot = FindRepoRoot();
        var dngFixture = Path.Combine(repoRoot, "lutools", "tests", "fixtures", "bayer-demosaic.dng");

        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-ipc-wire-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var photoCopy = Path.Combine(root, "wire-sample.dng");
                File.Copy(dngFixture, photoCopy);

                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "win-state"), width: 1360, height: 820);
                window.GpuMode.SelectedIndex = 1;
                window.Show();
                window.OpenFile(photoCopy);

                PumpUntil(() => window.EditStoreInstance != null && window.DocumentReadyForTests && window.HasPreviewResultForTests,
                    TimeSpan.FromSeconds(25));

                var maskAdj = window.CurrentSettingsForTests.Capture().Restore();
                maskAdj.LocalMasks = new LocalMaskStackSettings([
                    new LocalMaskLayer("mask-geom-1", "Face", true, false, 100.0,
                        [new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, op: LocalMaskOp.Add,
                            radial: new LocalMaskRadialParams(new(0.42, 0.36), 0.16, 0.21, 0, 55, 50))],
                        new LocalMaskAdjustments(ExposureEv: 0.25))
                ]);
                window.ApplyAgentMutation("setup-mask",
                    new Dictionary<string, object?> { ["local.masks"] = AgentV25ParameterMapper.SnapshotUIState(maskAdj, null)["local.masks"] },
                    "diff", "ui", true, AgentSessionSourceKind.Assistant, "Seed radial mask");

                var vlm = new MockScriptedVlmClient(
                [
                    new AgentVlmPlannerResponse("Brighten", new Dictionary<string, object?> { ["light.exposure"] = 0.4 }, "diff", Done: true)
                ]);
                var runTask = window.RunDarkroomAssistantAsync("Brighten subject", zeroWritePreview: true, vlmOverride: vlm);
                PumpUntil(() => runTask.IsCompleted, TimeSpan.FromSeconds(20));
                var runRes = runTask.GetAwaiter().GetResult();
                Assert.NotNull(runRes);
                Assert.True(runRes!.Succeeded);

                window.ApplyZeroWriteProposal();
                var afterLayer = Assert.Single(window.CurrentSettingsForTests.LocalMasks.Layers);
                var afterRadial = afterLayer.Components[0].Radial!;
                Assert.Equal(0.42, afterRadial.Center.X, 4);
                Assert.Equal(0.36, afterRadial.Center.Y, 4);
                Assert.Equal(0.16, afterRadial.RadiusX, 4);
                Assert.Equal(0.21, afterRadial.RadiusY, 4);

                window.AgentController.AutoTakeoverDecisionForTesting = true;
                var server = window.AgentIpcServerInstance!;
                var disc = JsonDocument.Parse(File.ReadAllText(server.DiscoveryFilePath)).RootElement;
                var token = disc.GetProperty("token").GetString()!;

                var pipeTask = Task.Run(async () =>
                {
                    using var client = new NamedPipeClientStream(".", server.PipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
                    await client.ConnectAsync(5000);
                    using var reader = new StreamReader(client, new UTF8Encoding(false), leaveOpen: true);
                    await using var writer = new StreamWriter(client, new UTF8Encoding(false), leaveOpen: true) { AutoFlush = true, NewLine = "\n" };

                    async Task<JsonElement> Rpc(int id, string method, object @params)
                    {
                        await writer.WriteLineAsync(JsonSerializer.Serialize(new { jsonrpc = "2.0", id, method, @params }));
                        return JsonDocument.Parse((await reader.ReadLineAsync())!).RootElement;
                    }

                    var authRes = await Rpc(1, "auth.authenticate", new { token });
                    Assert.True(authRes.GetProperty("result").GetProperty("authenticated").GetBoolean());

                    var capRes = (await Rpc(2, "capabilities", new { })).GetProperty("result");
                    Assert.Equal("windows", capRes.GetProperty("platform").GetString());
                    Assert.Equal(25, capRes.GetProperty("recipe_schema_version").GetInt32());
                    Assert.True(capRes.GetProperty("parameters").GetProperty("light.exposure").ValueKind == JsonValueKind.Object);

                    var stRes = (await Rpc(3, "get_state", new { })).GetProperty("result");
                    Assert.True(stRes.TryGetProperty("processing_version", out _));
                    Assert.True(stRes.TryGetProperty("provenance", out _));
                    Assert.Equal("v25", stRes.GetProperty("state_protocol").GetString());

                    var prevRes = (await Rpc(4, "render_preview", new
                    {
                        max_edge_px = 512,
                        format = "jpeg",
                        adjustments_override = new
                        {
                            units = "ui",
                            changes = new Dictionary<string, object?> { ["light.exposure"] = 0.35 }
                        }
                    })).GetProperty("result");
                    Assert.True(prevRes.GetProperty("zero_write").GetBoolean());
                    var prevScopes = prevRes.GetProperty("scopes");
                    Assert.True(prevScopes.TryGetProperty("luma_mean", out _));
                    Assert.True(prevScopes.TryGetProperty("shadow_clip_pct", out _));

                    var appRes = (await Rpc(5, "apply_edits", new
                    {
                        session_id = "wire-sess-01",
                        mode = "diff",
                        units = "ui",
                        changes = new Dictionary<string, object?> { ["light.shadows"] = 18.0 },
                        provenance = new
                        {
                            source_kind = "agent_cli",
                            source_note = "Nested provenance wire test",
                            source_timestamp_ms = 1765800099000L
                        }
                    })).GetProperty("result");
                    Assert.Equal("agent_cli", appRes.GetProperty("provenance").GetProperty("source_kind").GetString());
                    Assert.Equal("Nested provenance wire test", appRes.GetProperty("provenance").GetProperty("source_note").GetString());

                    // 无效蒙版值统一拒绝，不阻断其余字段，并在 clamped_fields 与 mask_edit 中汇报原因。
                    var mixedRes = (await Rpc(12, "apply_edits", new
                    {
                        session_id = "wire-sess-01",
                        changes = new Dictionary<string, object?> { ["light.contrast"] = 1.0, ["light.shadows"] = "abc", ["nope.field"] = 3, ["local.masks"] = "x" },
                        provenance = new { source_kind = "agent_cli", source_note = "Nested provenance wire test", source_timestamp_ms = 1765800099000L }
                    })).GetProperty("result");
                    Assert.Equal("""["light.contrast"]""", mixedRes.GetProperty("applied_fields").GetRawText());
                    Assert.Equal("""["local.masks"]""", mixedRes.GetProperty("clamped_fields").GetRawText());
                    Assert.Equal("refused", mixedRes.GetProperty("mask_edit").GetProperty("status").GetString());
                    Assert.Equal("malformed", mixedRes.GetProperty("mask_edit").GetProperty("reason").GetString());

                    const string maskData = "eJxjcGj4L6AAAAaDAfA";
                    async Task<JsonElement> ApplyMasks(int id, object layers) => await Rpc(id, "apply_edits", new
                    {
                        session_id = "wire-sess-01", changes = new { }, mask_stack = layers,
                        provenance = new { source_kind = "agent_cli", source_note = "Nested provenance wire test", source_timestamp_ms = 1765800099000L }
                    });
                    var maskRes = await ApplyMasks(6, JsonDocument.Parse($$$"""
                        [{"id":"subject","components":[{"id":"person","kind":"raster",
                          "raster":{"width":3,"height":2,"encoding":"zlib-r8","data":"{{{maskData}}}="}}],"adjustments":{"exposure_ev":0.5}}]
                        """).RootElement);
                    Assert.Contains("local.masks", maskRes.GetProperty("result").GetProperty("applied_fields").EnumerateArray().Select(f => f.GetString()));
                    Assert.Equal("applied", maskRes.GetProperty("result").GetProperty("mask_edit").GetProperty("status").GetString());
                    Assert.Equal(1, maskRes.GetProperty("result").GetProperty("mask_edit").GetProperty("added").GetInt32());
                    var listed = await Rpc(7, "get_state", new { });
                    Assert.DoesNotContain(maskData, maskRes.GetRawText());
                    Assert.DoesNotContain(maskData, listed.GetRawText());
                    var layers = listed.GetProperty("result").GetProperty("state_ui").GetProperty("local.masks").GetProperty("layers").GetRawText();

                    // 规则 7：把 get_state 原样发回零变化（applied_fields 为空，added/changed/removed 均为 0）。
                    var echo = (await ApplyMasks(8, JsonDocument.Parse(layers).RootElement)).GetProperty("result");
                    Assert.Equal("applied", echo.GetProperty("mask_edit").GetProperty("status").GetString());
                    Assert.Equal(0, echo.GetProperty("mask_edit").GetProperty("changed").GetInt32());
                    Assert.Equal("[]", echo.GetProperty("applied_fields").GetRawText());

                    // 规则 6：apply_edits 遇到不匹配或损坏的图像蒙版时跳过蒙版部分，在 mask_edit 与 clamped_fields 中报告拒绝。
                    var refused = (await ApplyMasks(9, JsonDocument.Parse(layers.Replace("person", "dog")).RootElement)).GetProperty("result");
                    Assert.Contains("local.masks", refused.GetProperty("clamped_fields").EnumerateArray().Select(f => f.GetString()));
                    Assert.Equal("refused", refused.GetProperty("mask_edit").GetProperty("status").GetString());
                    Assert.Equal("raster_mismatch", refused.GetProperty("mask_edit").GetProperty("reason").GetString());
                    var damaged = (await ApplyMasks(10, JsonDocument.Parse(layers.Replace("\"width\"", "\"data\":\"AAAA\",\"width\"")).RootElement)).GetProperty("result");
                    Assert.Contains("local.masks", damaged.GetProperty("clamped_fields").EnumerateArray().Select(f => f.GetString()));
                    Assert.Equal("raster_mismatch", damaged.GetProperty("mask_edit").GetProperty("reason").GetString());

                    // 规则 5：null / [] 是无害空操作，保留已有蒙版。
                    var cleared = (await ApplyMasks(12, JsonDocument.Parse("null").RootElement)).GetProperty("result");
                    Assert.Equal("applied", cleared.GetProperty("mask_edit").GetProperty("status").GetString());
                    Assert.Equal(0, cleared.GetProperty("mask_edit").GetProperty("removed").GetInt32());
                    Assert.Equal("[]", cleared.GetProperty("clamped_fields").GetRawText());

                    var shape = JsonDocument.Parse("""[{"id":"z","kind":"radial"}]""").RootElement;
                    var listInChanges = new Dictionary<string, JsonElement> { ["local.masks"] = JsonDocument.Parse(layers).RootElement };
                    var twoLists = await Rpc(15, "apply_edits", new
                    {
                        session_id = "wire-sess-01", changes = listInChanges, mask_stack = shape,
                        provenance = new { source_kind = "agent_cli", source_note = "Nested provenance wire test", source_timestamp_ms = 1765800099000L }
                    });
                    Assert.Contains("local.masks", twoLists.GetProperty("result").GetProperty("clamped_fields").EnumerateArray().Select(f => f.GetString()));
                    Assert.Equal("multiple_lists", twoLists.GetProperty("result").GetProperty("mask_edit").GetProperty("reason").GetString());
                    var twoListsPreview = await Rpc(16, "render_preview", new { adjustments_override = new { changes = listInChanges, mask_stack = shape } });
                    Assert.Contains("Mask edit refused (multiple_lists)", twoListsPreview.GetProperty("error").GetProperty("message").GetString());
                    async Task<JsonElement> PreviewMasks(int id, string masks) => await Rpc(id, "render_preview", new
                    {
                        max_edge_px = 64, adjustments_override = new { changes = new { }, mask_stack = JsonDocument.Parse(masks).RootElement }
                    });
                    Assert.True((await PreviewMasks(13, layers)).GetProperty("result").TryGetProperty("image_base64", out _));
                    var refusedPreview = await PreviewMasks(14, layers.Replace("\"width\"", "\"data\":\"AAAA\",\"width\""));
                    Assert.Contains("Mask edit refused (raster_mismatch)", refusedPreview.GetProperty("error").GetProperty("message").GetString());
                    var after = await Rpc(11, "get_state", new { });
                    Assert.Equal(layers, after.GetProperty("result").GetProperty("state_ui").GetProperty("local.masks").GetProperty("layers").GetRawText());
                });

                PumpUntil(() => pipeTask.IsCompleted, TimeSpan.FromSeconds(25));
                pipeTask.GetAwaiter().GetResult();

                // 规则 1：追加 subject 图像蒙版图层不得删除原有的 mask-geom-1 径向蒙版图层。
                Assert.Equal(2, window.CurrentSettingsForTests.LocalMasks.Layers.Count);
                Assert.Equal("mask-geom-1", window.CurrentSettingsForTests.LocalMasks.Layers[0].Id);
                Assert.Equal("subject", window.CurrentSettingsForTests.LocalMasks.Layers[1].Id);
                var keptMask = Assert.Single(window.CurrentSettingsForTests.LocalMasks.Layers[1].Components).Raster!;
                Assert.Equal("eJxjcGj4L6AAAAaDAfA=", keptMask.Data);

                var dbProv = window.EditStoreInstance!.ReadProvenance(photoCopy);
                Assert.Equal(EditSourceKind.AgentCli, dbProv.SourceKind);
                Assert.Equal("Nested provenance wire test", dbProv.SourceNote);
                Assert.Equal(1765800099000L, dbProv.SourceTimestampMs);
            }
            finally
            {
                try { window?.Close(); } catch { }
                try { Directory.Delete(root, true); } catch { }
            }
        });
    }

    private static void AwaitWithPump(Task task, TimeSpan timeout)
    {
        PumpUntil(() => task.IsCompleted, timeout);
        task.GetAwaiter().GetResult();
    }

    private static IEnumerable<DependencyObject> LogicalDescendants(DependencyObject root)
    {
        foreach (var child in LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>())
        {
            yield return child;
            foreach (var d in LogicalDescendants(child)) yield return d;
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void MainWindow_TakeoverLockAndBshScopesAndProvenanceWorkEndToEnd()
    {
        var repoRoot = FindRepoRoot();
        var dngFixture = Path.Combine(repoRoot, "lutools", "tests", "fixtures", "bayer-demosaic.dng");
        Assert.True(File.Exists(dngFixture));

        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-win-agent-wpf-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var photoCopy = Path.Combine(root, "photo.dng");
                File.Copy(dngFixture, photoCopy);

                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "win-state"), width: 1360, height: 820);
                window.GpuMode.SelectedIndex = 1;
                window.Show();
                window.OpenFile(photoCopy);

                PumpUntil(() => window.EditStoreInstance != null && window.DocumentReadyForTests && window.HasPreviewResultForTests,
                    TimeSpan.FromSeconds(25));

                Assert.True(window.AgentSettingsStore.IpcTakeoverEnabled);
                var settingsDlg = window.CreateSettingsWindow();
                settingsDlg.SelectCategoryForTests(4);
                var ipcCheck = LogicalDescendants(settingsDlg).OfType<CheckBox>()
                    .Single(c => AutomationProperties.GetAutomationId(c) == "settings.agent.ipcTakeover");
                Assert.True(ipcCheck.IsChecked == true);
                settingsDlg.Close();

                var (previewBytes, pw, ph, scopes) = window.RenderZeroWritePreviewAndScopes(
                    window.CurrentSettingsForTests,
                    window.CurrentLutForTests,
                    512,
                    "jpeg",
                    [new AgentRegionAnchor("center", 0.5, 0.5, "skin")]);
                Assert.True(previewBytes.Length > 100);
                Assert.True(pw > 0 && ph > 0);
                Assert.True(scopes.SkinAnchor.Detected);

                var mut = window.ApplyAgentMutation(
                    "sess-wpf-01",
                    new Dictionary<string, object?> { ["light.exposure"] = 0.6 },
                    mode: "diff",
                    units: "ui",
                    confirmLargeJump: false,
                    sourceKind: AgentSessionSourceKind.Mcp,
                    sourceNote: "WPF E2E brighten");
                Assert.Contains("light.exposure", mut.AppliedFields);
                var prov = window.EditStoreInstance!.ReadProvenance(photoCopy);
                Assert.Equal(EditSourceKind.AgentMcp, prov.SourceKind);
                Assert.Equal("WPF E2E brighten", prov.SourceNote);
                var snaps = window.EditStoreInstance!.ListSnapshots(photoCopy, EditSnapshotRendition.Sdr);
                Assert.Contains(snaps.Snapshots, s => s.Name.Contains("Before agent edit", StringComparison.Ordinal) ||
                                                        s.Name.Contains("接管前基准", StringComparison.Ordinal));

                window.AgentController.AutoTakeoverDecisionForTesting = true;
                AwaitWithPump(window.AgentController.RequestTakeoverApprovalIfNeededAsync(
                    "sess-lock", AgentSessionSourceKind.Mcp, "Lock test"), TimeSpan.FromSeconds(10));
                PumpUntil(() => window.IsAgentTakeoverLocked && window.AgentTakeoverBanner.Visibility == Visibility.Visible,
                    TimeSpan.FromSeconds(5));

                Assert.False(window.ValueSlider.IsEnabled);
                Assert.False(window.OpenPhoto.IsEnabled);
                Assert.False(window.QuickPresetSurface.IsEnabled);
                Assert.False(window.AsShotButton.IsEnabled);
                Assert.False(window.MenuAsShot.IsEnabled);
                Assert.False(window.SwitchToNeutralLookButton.IsEnabled);
                Assert.True(window.ScopesPanelHost.IsEnabled);
                Assert.True(window.CompareButton.IsEnabled);
                Assert.True(window.ZoomButton.IsEnabled);

                var stopBtn = LogicalDescendants(window.AgentTakeoverBanner).OfType<Button>()
                    .Single(b => AutomationProperties.GetAutomationId(b) == "agent.takeover.stop");
                Assert.True(stopBtn.IsEnabled);
                stopBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                PumpUntil(() => !window.IsAgentTakeoverLocked, TimeSpan.FromSeconds(5));
                Assert.True(window.ValueSlider.IsEnabled);
                Assert.True(window.AgentController.IsSessionRevoked("sess-lock"));

                window.RestoreBeforeAgentEdit();
                PumpUntil(() => Math.Abs(window.CurrentSettingsForTests[Parameter.Exposure]) < 0.05, TimeSpan.FromSeconds(5));
            }
            finally
            {
                try { window?.Close(); } catch { }
                try { Directory.Delete(root, true); } catch { }
            }
        });
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void MainWindow_MaskPartRefusedAtApplyIsNotShownAsApplied()
    {
        var dngFixture = Path.Combine(FindRepoRoot(), "lutools", "tests", "fixtures", "bayer-demosaic.dng");
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-win-agent-refused-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var photoCopy = Path.Combine(root, "photo.dng");
                File.Copy(dngFixture, photoCopy);
                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "win-state"), width: 1360, height: 820);
                window.GpuMode.SelectedIndex = 1;
                window.Show();
                window.OpenFile(photoCopy);
                PumpUntil(() => window.EditStoreInstance != null && window.DocumentReadyForTests && window.HasPreviewResultForTests,
                    TimeSpan.FromSeconds(25));

                static object Json(string text) => JsonDocument.Parse(text).RootElement;
                window.ApplyAgentMutation("setup-mask",
                    new Dictionary<string, object?> { ["local.masks"] = Json("""[{"id":"sky","kind":"linear"}]""") },
                    "diff", "ui", true, AgentSessionSourceKind.Assistant, "Seed mask");

                void SetHdr(bool on)
                {
                    window.CurrentSettingsForTests.SetHDRMode(on, sourceIsHDR: true, cameraRaw: true);
                    window.MarkEditedForTests();
                    Assert.True(window.SaveEditsForTests());
                }
                double Amount() => Assert.Single(window.CurrentSettingsForTests.LocalMasks.Layers).Amount;
                FrameworkElement Part(string id) => LogicalDescendants(window.DarkroomAssistantHost).OfType<FrameworkElement>()
                    .Single(e => AutomationProperties.GetAutomationId(e) == id);
                string Card() => Part("assistant.proposalCard") is { Visibility: Visibility.Visible } card
                    ? string.Join("\n", LogicalDescendants(card).OfType<TextBlock>().Select(t => t.Text))
                    : "";
                string Notice() => ((TextBlock)Part("assistant.noticeBanner")).Text;
                void Run(bool preview, Dictionary<string, object?> changes, Action? whilePlanning = null)
                {
                    var planned = false;
                    var run = window.RunDarkroomAssistantAsync("edit", preview, new MockScriptedVlmClient(_ =>
                    {
                        if (planned) return new AgentVlmPlannerResponse("Done", new Dictionary<string, object?>(), "diff", Done: true);
                        planned = true;
                        if (whilePlanning != null) window.Dispatcher.Invoke(whilePlanning);
                        return new AgentVlmPlannerResponse("Edit", changes, "diff", Done: true);
                    }));
                    PumpUntil(() => run.IsCompleted, TimeSpan.FromSeconds(20));
                    Assert.True(run.GetAwaiter().GetResult()?.Succeeded, window.LastAssistantErrorForTests);
                }

                var title = Loc.Text("暗房助手方案已应用");
                var masksChanged = Loc.Text("修改 1 个蒙版");
                var refusal = Loc.Text("HDR 模式下无法编辑蒙版，已保留原有蒙版。");

                // 生成提案后切到 HDR：应用时蒙版部分被拒，卡片只列曝光，提示写拒绝原因。
                Run(true, new() { ["local.masks"] = Json("""[{"id":"sky","amount":40}]"""), ["light.exposure"] = 0.3 });
                Assert.Contains(masksChanged, Card());
                SetHdr(true);
                window.ApplyZeroWriteProposal();
                Assert.Equal(refusal, Notice());
                Assert.Contains(title, Card());
                Assert.Contains("light.exposure", Card());
                Assert.DoesNotContain(masksChanged, Card());
                Assert.DoesNotContain("local.masks", Card());
                Assert.Equal(100, Amount());

                // 提案只有蒙版：什么都没写入，不显示“已应用”。
                SetHdr(false);
                Run(true, new() { ["local.masks"] = Json("""[{"id":"sky","amount":40}]""") });
                SetHdr(true);
                window.ApplyZeroWriteProposal();
                Assert.Equal(refusal, Notice());
                Assert.Equal("", Card());
                Assert.Equal(100, Amount());

                // 不经试看直接写入时同样如此。
                SetHdr(false);
                Run(false, new() { ["local.masks"] = Json("""[{"id":"sky","amount":40}]"""), ["light.contrast"] = 5.0 }, () => SetHdr(true));
                Assert.Equal(refusal, Notice());
                Assert.Contains("light.contrast", Card());
                Assert.DoesNotContain(masksChanged, Card());
                Assert.DoesNotContain("local.masks", Card());
                Assert.Equal(100, Amount());

                // 没被拒时照常全部列出。
                SetHdr(false);
                Run(false, new() { ["local.masks"] = Json("""[{"id":"sky","amount":60}]"""), ["light.contrast"] = 3.0 });
                Assert.Equal("", Notice());
                Assert.Contains(title, Card());
                Assert.Contains(masksChanged, Card());
                Assert.Contains("light.contrast", Card());
                Assert.Equal(60, Amount());

                // 助手没有改动：上一次的撤销步不能让卡片又说“已应用”。
                Run(false, new() { ["light.exposure"] = 0.0 });
                Assert.Equal(Loc.Text("未产生参数变化"), Notice());
                Assert.Equal("", Card());
            }
            finally
            {
                try { window?.Close(); } catch { }
                try { Directory.Delete(root, true); } catch { }
            }
        });
    }

    private static void PumpUntil(Func<bool> condition, TimeSpan timeout)
    {
        var deadline = DateTime.UtcNow + timeout;
        while (!condition() && DateTime.UtcNow < deadline)
        {
            var frame = new System.Windows.Threading.DispatcherFrame();
            System.Windows.Threading.Dispatcher.CurrentDispatcher.BeginInvoke(
                System.Windows.Threading.DispatcherPriority.Background,
                new Action(() => frame.Continue = false));
            System.Windows.Threading.Dispatcher.PushFrame(frame);
            System.Threading.Thread.Sleep(20);
        }
        Assert.True(condition(), "Timed out waiting for WPF condition.");
    }
}
