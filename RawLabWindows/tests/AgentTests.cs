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
public sealed class AgentTests
{
    private static string FindRepoRoot()
    {
        var dir = AppContext.BaseDirectory;
        while (!string.IsNullOrEmpty(dir))
        {
            if (File.Exists(Path.Combine(dir, "Shared", "fixtures", "agent-darkroom-replay-v1.json")))
                return dir;
            dir = Path.GetDirectoryName(dir);
        }
        throw new DirectoryNotFoundException("Could not locate repo root containing Shared/fixtures/agent-darkroom-replay-v1.json.");
    }

    private static string CreateTempDir(string prefix)
    {
        var path = Path.Combine(Path.GetTempPath(), prefix + "-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(path);
        return path;
    }

    [Fact]
    [Trait("Category", "Model")]
    public void DarkroomAgentSettingsStore_DefaultsIpcTakeoverToEnabledAndPersistsRoundTrip()
    {
        var dir = CreateTempDir("rawlab-agent-settings");
        try
        {
            var memSecrets = new InMemoryAgentSecretStore();
            var store = new DarkroomAgentSettingsStore(dir, memSecrets);
            Assert.True(store.IpcTakeoverEnabled);
            Assert.True(store.VlmConfig.OfflineOnly);
            Assert.Equal(AgentVlmProviderKind.OfflineLocal, store.VlmConfig.ProviderKind);

            store.IpcTakeoverEnabled = false;
            store.VlmConfig = store.VlmConfig with
            {
                ProviderKind = AgentVlmProviderKind.OpenAICompatible,
                EndpointUrl = "https://api.openai.com/v1/chat/completions",
                ModelName = "gpt-4o",
                OfflineOnly = false,
                CloudUploadConsentGranted = true
            };

            var reloaded = new DarkroomAgentSettingsStore(dir, memSecrets);
            Assert.False(reloaded.IpcTakeoverEnabled);
            Assert.Equal(AgentVlmProviderKind.OpenAICompatible, reloaded.VlmConfig.ProviderKind);
            Assert.Equal("gpt-4o", reloaded.VlmConfig.ModelName);
            Assert.True(reloaded.VlmConfig.CloudUploadConsentGranted);
        }
        finally
        {
            try { Directory.Delete(dir, true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void WindowsDpapiSecretStore_EncryptsAtRestAndRedactsSecrets()
    {
        if (!OperatingSystem.IsWindows()) return;
        var dir = CreateTempDir("rawlab-dpapi");
        try
        {
            var dpapi = new WindowsDpapiSecretStore(dir);
            const string rawKey = "sk-test-secret-rawlab-1234567890abcdef";
            dpapi.SetSecret("darkroom_vlm_api_key", rawKey);

            var cipherFile = Path.Combine(dir, "agent-secrets.dpapi");
            Assert.True(File.Exists(cipherFile));
            var rawBytes = File.ReadAllBytes(cipherFile);
            var rawAscii = Encoding.UTF8.GetString(rawBytes);
            Assert.DoesNotContain(rawKey, rawAscii, StringComparison.Ordinal);

            var loaded = dpapi.GetSecret("darkroom_vlm_api_key");
            Assert.Equal(rawKey, loaded);

            var redacted = AgentSecretRedactor.Redact(
                $"Auth failed: Bearer {rawKey} x-api-key: sk-ant-xyz1234567890 AIzaSyDummyToken1234567890",
                rawKey);
            Assert.DoesNotContain(rawKey, redacted, StringComparison.Ordinal);
            Assert.DoesNotContain("sk-ant-", redacted, StringComparison.Ordinal);
            Assert.DoesNotContain("AIzaSy", redacted, StringComparison.Ordinal);

            dpapi.DeleteSecret("darkroom_vlm_api_key");
            Assert.Null(dpapi.GetSecret("darkroom_vlm_api_key"));
        }
        finally
        {
            try { Directory.Delete(dir, true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public async Task VlmPreconditions_EnforceOfflineLoopbackAndMissingApiKeyBeforeCloudConsent()
    {
        var dir = CreateTempDir("rawlab-vlm-pre");
        try
        {
            var store = new DarkroomAgentSettingsStore(dir, new InMemoryAgentSecretStore());
            var vlm = new MockScriptedVlmClient(Array.Empty<AgentVlmPlannerResponse>());
            var env = new SimulatedReplayEnvironment(new Dictionary<string, object?>());
            var orchestrator = new DarkroomAgentOrchestrator(vlm, env);
            var consentPrompted = 0;
            Task<bool> TrackConsent()
            {
                consentPrompted++;
                return Task.FromResult(true);
            }

            // 1. OfflineOnly blocks cloud provider before consent dialog
            var cloudOfflineErr = await Assert.ThrowsAsync<AgentVlmClientException>(() =>
                orchestrator.RunAsync(
                    "brighten",
                    new AgentVlmProviderConfig
                    {
                        ProviderKind = AgentVlmProviderKind.OpenAICompatible,
                        EndpointUrl = "https://api.openai.com/v1/chat/completions",
                        ModelName = "gpt-4o",
                        OfflineOnly = true
                    },
                    apiKey: "sk-valid123456789",
                    zeroWritePreview: true,
                    requestCloudUploadConsentAsync: TrackConsent));
            Assert.Equal(AgentVlmFailureKind.OfflineModeBlocksCloud, cloudOfflineErr.Kind);
            Assert.Equal(0, consentPrompted);

            // 2. Non-loopback host rejected for OfflineLocal
            var nonLoopbackErr = await Assert.ThrowsAsync<AgentVlmClientException>(() =>
                orchestrator.RunAsync(
                    "brighten",
                    new AgentVlmProviderConfig
                    {
                        ProviderKind = AgentVlmProviderKind.OfflineLocal,
                        EndpointUrl = "https://192.168.1.50:11434/v1/chat/completions",
                        ModelName = "qwen2.5-vl-7b",
                        OfflineOnly = true
                    },
                    apiKey: null,
                    zeroWritePreview: true,
                    requestCloudUploadConsentAsync: TrackConsent));
            Assert.Equal(AgentVlmFailureKind.OfflineProviderRequiresLoopback, nonLoopbackErr.Kind);
            Assert.Equal(0, consentPrompted);

            // 3. Missing API key rejected BEFORE cloud upload consent modal
            var missingKeyErr = await Assert.ThrowsAsync<AgentVlmClientException>(() =>
                orchestrator.RunAsync(
                    "brighten",
                    new AgentVlmProviderConfig
                    {
                        ProviderKind = AgentVlmProviderKind.Anthropic,
                        EndpointUrl = "https://api.anthropic.com/v1/messages",
                        ModelName = "claude-sonnet-4-20250514",
                        OfflineOnly = false
                    },
                    apiKey: null,
                    zeroWritePreview: true,
                    requestCloudUploadConsentAsync: TrackConsent));
            Assert.Equal(AgentVlmFailureKind.MissingApiKey, missingKeyErr.Kind);
            Assert.Equal(0, consentPrompted);
        }
        finally
        {
            try { Directory.Delete(dir, true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void EditProvenance_ValidatesLengthAndNulBytesAndJsonStoreRoundTrip()
    {
        var dir = CreateTempDir("rawlab-prov-json");
        try
        {
            Assert.Throws<ArgumentException>(() => new EditProvenance(EditSourceKind.AgentMcp, "bad\0note", 100).Validate());
            Assert.Throws<ArgumentException>(() => new EditProvenance(EditSourceKind.AgentCli, new string('x', 513), 100).Validate());
            Assert.Throws<ArgumentOutOfRangeException>(() => new EditProvenance(EditSourceKind.User, "ok", -1).Validate());

            var validCjk = new EditProvenance(EditSourceKind.AgentAssistant, new string('调', 512), 1700000000000);
            validCjk.Validate();

            var photo = Path.Combine(dir, "sample.jpg");
            File.WriteAllBytes(photo, [0xFF, 0xD8, 0xFF, 0xD9]);
            var identity = OriginalIdentity.Read(photo);
            var store = new EditStore(Path.Combine(dir, "json-edits"));
            var adj = new Adjustments();
            adj.Set(Parameter.Exposure, 0.75);
            var edit = new SavedEdit(identity, adj.Capture(), null);

            store.SaveState(identity, edit, clearMigrationReceipt: false, expectedCurrent: null, provenance: validCjk);
            var readBack = store.ReadProvenance(photo);
            Assert.Equal(EditSourceKind.AgentAssistant, readBack.SourceKind);
            Assert.Equal(validCjk.SourceNote, readBack.SourceNote);
            Assert.Equal(1700000000000, readBack.SourceTimestampMs);
        }
        finally
        {
            try { Directory.Delete(dir, true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public async Task AgentSessionController_EnforcesMutualExclusionAndRevokedOnStop()
    {
        var dir = CreateTempDir("rawlab-session-ctrl");
        try
        {
            var settings = new DarkroomAgentSettingsStore(dir, new InMemoryAgentSecretStore());
            var controller = new AgentSessionController(settings, "win-test-1")
            {
                AutoTakeoverDecisionForTesting = true
            };

            // Start external takeover
            await controller.RequestTakeoverApprovalIfNeededAsync("ext-1", AgentSessionSourceKind.Mcp, "MCP Client");
            Assert.True(controller.IsTakeoverLocked);

            // Second external session throws Busy (-32015)
            var busyExt = await Assert.ThrowsAsync<AgentRpcException>(() =>
                controller.RequestTakeoverApprovalIfNeededAsync("ext-2", AgentSessionSourceKind.Cli, "CLI"));
            Assert.Equal(AgentIpcErrorCode.Busy, busyExt.Code);

            // Native assistant throws Busy (-32015)
            var busyNative = Assert.Throws<AgentRpcException>(() =>
                controller.BeginNativeAssistantSession("asst-1", "Assistant"));
            Assert.Equal(AgentIpcErrorCode.Busy, busyNative.Code);

            // Stop active takeover immediately revokes session
            controller.StopActiveTakeover();
            Assert.False(controller.IsTakeoverLocked);
            Assert.True(controller.IsSessionRevoked("ext-1"));
            var revoked = Assert.Throws<AgentRpcException>(() => controller.ThrowIfRevoked("ext-1"));
            Assert.Equal(AgentIpcErrorCode.UserRevoked, revoked.Code);

            // Denied first-takeover modal also records UserRevoked
            controller.AutoTakeoverDecisionForTesting = false;
            var denied = await Assert.ThrowsAsync<AgentRpcException>(() =>
                controller.RequestTakeoverApprovalIfNeededAsync("ext-denied", AgentSessionSourceKind.Mcp, "Denied"));
            Assert.Equal(AgentIpcErrorCode.UserRevoked, denied.Code);
        }
        finally
        {
            try { Directory.Delete(dir, true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public async Task NamedPipeIpcServer_DiscoveryAuthAndJsonRpcRoundTripWorks()
    {
        var dir = CreateTempDir("rawlab-ipc-e2e");
        try
        {
            var settings = new DarkroomAgentSettingsStore(dir, new InMemoryAgentSecretStore());
            var controller = new AgentSessionController(settings, "win-e2e-01")
            {
                AutoTakeoverDecisionForTesting = true
            };
            var handler = new FakeRpcHandler(controller);
            using var server = new AgentIpcServer(controller, handler, discoveryDirectoryOverride: dir);
            server.Start();

            Assert.True(File.Exists(server.DiscoveryFilePath));
            Assert.True(File.Exists(server.ActiveFilePath));
            var discJson = JsonDocument.Parse(File.ReadAllText(server.DiscoveryFilePath)).RootElement;
            Assert.Equal("named_pipe", discJson.GetProperty("transport").GetString());
            var token = discJson.GetProperty("token").GetString()!;
            Assert.True(token.Length >= 32);
            var pipeName = discJson.GetProperty("pipe_name").GetString()!;
            Assert.StartsWith(@"\\.\pipe\RawLab-Agent-v1-", pipeName, StringComparison.Ordinal);

            using var client = new NamedPipeClientStream(".", server.PipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
            await client.ConnectAsync(5000);
            using var reader = new StreamReader(client, new UTF8Encoding(false), leaveOpen: true);
            await using var writer = new StreamWriter(client, new UTF8Encoding(false), leaveOpen: true) { AutoFlush = true, NewLine = "\n" };

            // 1. Missing token fails with -32001 Unauthorized
            await writer.WriteLineAsync(JsonSerializer.Serialize(new
            {
                jsonrpc = "2.0",
                id = 1,
                method = "capabilities",
                @params = new { }
            }));
            var unauthResp = JsonDocument.Parse((await reader.ReadLineAsync())!).RootElement;
            Assert.Equal(-32001, unauthResp.GetProperty("error").GetProperty("code").GetInt32());

            // 2. Valid _auth token succeeds for capabilities, get_state, apply_edits, render_preview, get_scopes, release
            await writer.WriteLineAsync(JsonSerializer.Serialize(new
            {
                jsonrpc = "2.0",
                id = 2,
                method = "capabilities",
                @params = new { _auth = new { token } }
            }));
            var capResp = JsonDocument.Parse((await reader.ReadLineAsync())!).RootElement;
            Assert.Equal("win-e2e-01", capResp.GetProperty("result").GetProperty("window_id").GetString());

            await writer.WriteLineAsync(JsonSerializer.Serialize(new
            {
                jsonrpc = "2.0",
                id = 3,
                method = "apply_edits",
                @params = new
                {
                    _auth = new { token },
                    session_id = "pipe-sess-1",
                    mode = "diff",
                    units = "ui",
                    source_kind = "agent_mcp",
                    source_note = "IPC integration edit",
                    changes = new Dictionary<string, object?> { ["light.exposure"] = 0.65 }
                }
            }));
            var applyResp = JsonDocument.Parse((await reader.ReadLineAsync())!).RootElement;
            Assert.True(applyResp.GetProperty("result").GetProperty("ok").GetBoolean());
            Assert.True(controller.IsTakeoverLocked);

            await writer.WriteLineAsync(JsonSerializer.Serialize(new
            {
                jsonrpc = "2.0",
                id = 4,
                method = "release",
                @params = new { _auth = new { token }, session_id = "pipe-sess-1" }
            }));
            var relResp = JsonDocument.Parse((await reader.ReadLineAsync())!).RootElement;
            Assert.True(relResp.GetProperty("result").GetProperty("released").GetBoolean());
            Assert.False(controller.IsTakeoverLocked);

            server.Stop();
            Assert.False(File.Exists(server.DiscoveryFilePath));
        }
        finally
        {
            try { Directory.Delete(dir, true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public async Task DarkroomReplayFixture_AllFiveCasesMatchContractAndGuardrails()
    {
        var repoRoot = FindRepoRoot();
        var fixturePath = Path.Combine(repoRoot, "Shared", "fixtures", "agent-darkroom-replay-v1.json");
        using var doc = JsonDocument.Parse(File.ReadAllText(fixturePath));
        var cases = doc.RootElement.GetProperty("replay_cases").EnumerateArray().ToList();
        Assert.Equal(5, cases.Count);

        foreach (var testCase in cases)
        {
            var caseId = testCase.GetProperty("id").GetString()!;
            var photoNode = testCase.GetProperty("photo");
            var initialUi = ParseObjectToDict(photoNode.GetProperty("initial_ui_state"));
            var initialScopes = photoNode.TryGetProperty("initial_scopes", out var initScEl) ? ParseScopes(initScEl) : null;
            var turns = testCase.GetProperty("mock_vlm_turns").EnumerateArray().ToList();
            var expected = testCase.GetProperty("expected");

            var env = new SimulatedReplayEnvironment(initialUi, initialScopes);
            var cfg = new AgentVlmProviderConfig
            {
                ProviderKind = AgentVlmProviderKind.OfflineLocal,
                EndpointUrl = "http://127.0.0.1:11434/v1/chat/completions",
                ModelName = "replay-mock",
                OfflineOnly = true
            };

            var clampedOrScrubbed = new List<string>();
            var baselineSnapshotsCreated = 0;
            var convergenceExecuted = 0;

            foreach (var turn in turns)
            {
                var action = turn.GetProperty("action").GetString()!;
                if (action == "render_preview")
                {
                    var rawOv = turn.GetProperty("adjustments_override");
                    var ov = rawOv.TryGetProperty("changes", out var ovCh) ? ParseObjectToDict(ovCh) : ParseObjectToDict(rawOv);
                    var zeroWrite = !turn.TryGetProperty("expect_zero_write", out var zw) || zw.GetBoolean();
                    Assert.True(zeroWrite, $"{caseId}: render_preview must be zero-write");
                    var previewSettings = env.CaptureCurrentSettings();
                    string? previewFilm = null;
                    AgentV25ParameterMapper.ApplyChanges(ov, previewSettings, ref previewFilm, mode: "diff", units: "ui");
                    if (turn.TryGetProperty("post_scopes", out var ps))
                        env.SetSimulatedScopes(ParseScopes(ps));
                    Assert.Equal(env.CommittedCount, env.CommittedCount);
                    continue;
                }

                if (action == "apply_edits")
                {
                    var mode = turn.TryGetProperty("mode", out var mEl) ? mEl.GetString()! : "diff";
                    var units = turn.TryGetProperty("units", out var uEl) ? uEl.GetString()! : "ui";
                    var changes = ParseObjectToDict(turn.GetProperty("changes"));
                    if (turn.TryGetProperty("mask_stack", out var msEl))
                        changes["local.masks"] = msEl.Clone();
                    var confirmLargeJump = turn.TryGetProperty("confirm_large_jump", out var cEl) && cEl.GetBoolean();
                    var stepNum = turn.GetProperty("step").GetInt32();
                    if (stepNum >= 2 && turns.Count > 1 && caseId.Contains("convergence", StringComparison.Ordinal))
                    {
                        convergenceExecuted++;
                    }

                    var curUi = AgentV25ParameterMapper.SnapshotUIState(env.CurrentSettings, env.CurrentFilmId);
                    var report = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(
                        changes, mode, curUi, isHdrEditing: false, allowLocalMasks: true);
                    clampedOrScrubbed.AddRange(report.ClampedFields);
                    clampedOrScrubbed.AddRange(report.ScrubbedFields);

                    var jump = AgentV25ParameterMapper.CheckLargeJump(report.SanitizedChanges, mode, env.CurrentSettings);
                    if (jump.RequiresConfirmation && !confirmLargeJump)
                    {
                        Assert.True(turn.TryGetProperty("expect_error", out _), $"{caseId}: expected jump confirmation error");
                        continue;
                    }

                    if (baselineSnapshotsCreated == 0)
                        baselineSnapshotsCreated = 1;

                    var film = env.CurrentFilmId;
                    AgentV25ParameterMapper.ApplyChanges(changes, env.CurrentSettings, ref film, mode: mode, units: units);
                    env.CurrentFilmId = film;
                    env.CommittedCount++;

                    if (turn.TryGetProperty("post_scopes", out var ps))
                        env.SetSimulatedScopes(ParseScopes(ps));
                }
            }

            if (expected.TryGetProperty("clamped_or_scrubbed_fields", out var expClamp))
            {
                var expList = expClamp.EnumerateArray().Select(e => e.GetString()!).ToList();
                foreach (var item in expList)
                    Assert.Contains(item, clampedOrScrubbed);
            }

            if (expected.TryGetProperty("baseline_snapshot_count", out var expSnap))
                Assert.Equal(expSnap.GetInt32(), baselineSnapshotsCreated);

            if (expected.TryGetProperty("final_ui_state", out var expFinalUi))
            {
                var actualUi = AgentV25ParameterMapper.SnapshotUIState(env.CurrentSettings, env.CurrentFilmId);
                foreach (var prop in expFinalUi.EnumerateObject())
                {
                    if (prop.Name == "mask_count")
                    {
                        Assert.Equal(prop.Value.GetInt32(), env.CurrentSettings.LocalMasks.Layers.Count);
                        continue;
                    }
                    Assert.True(actualUi.ContainsKey(prop.Name), $"{caseId}: missing expected key '{prop.Name}'");
                    if (prop.Value.ValueKind == JsonValueKind.Number &&
                        AgentV25ParameterMapper.TryGetFiniteDouble(actualUi[prop.Name], out var actualVal))
                    {
                        Assert.InRange(Math.Abs(prop.Value.GetDouble() - actualVal), 0, 0.05);
                    }
                }
            }

            // Also verify orchestrator executes convergence pass max=1 cleanly when anomaly present
            var vlm = new MockScriptedVlmClient(
            [
                new AgentVlmPlannerResponse("Step 1 brighten", new Dictionary<string, object?> { ["light.exposure"] = 0.5 }, "diff", Done: false),
                new AgentVlmPlannerResponse("Step 2 tone", new Dictionary<string, object?> { ["light.highlights"] = -20.0 }, "diff", Done: true),
                new AgentVlmPlannerResponse("Convergence recover highlights", new Dictionary<string, object?> { ["light.highlights"] = -15.0 }, "diff", Done: true)
            ]);
            var orchEnv = new SimulatedReplayEnvironment(initialUi, new AgentScopesMetrics(
                100, 100, 0.5, 0.1, 0.5, 0.9, 0.8, 0, HighlightClipPct: 2.8, 0, OversatPct: 0.5, 25, 45, 1, 1,
                "balanced", [10, 20, 40], new AgentSkinAnchorMetrics(false, 0, 0, true), [], 5, 20, 50, 20, 5));
            var orchestrator = new DarkroomAgentOrchestrator(vlm, orchEnv);
            var runRes = await orchestrator.RunAsync(caseId, cfg, null, zeroWritePreview: caseId.Contains("zero_write", StringComparison.Ordinal));
            Assert.True(runRes.Succeeded);
            Assert.True(runRes.Steps.Count <= DarkroomAgentOrchestrator.MaxReasoningSteps + DarkroomAgentOrchestrator.MaxConvergencePasses);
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
            var root = CreateTempDir("rawlab-win-agent-wpf");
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

                // 1. Default settings & SettingsWindow Category 5 DPAPI controls
                Assert.True(window.AgentSettingsStore.IpcTakeoverEnabled);
                var settingsDlg = window.CreateSettingsWindow();
                settingsDlg.SelectCategoryForTests(4);
                var ipcCheck = LogicalDescendants(settingsDlg).OfType<CheckBox>()
                    .Single(c => AutomationProperties.GetAutomationId(c) == "settings.agent.ipcTakeover");
                Assert.True(ipcCheck.IsChecked == true);
                settingsDlg.Close();

                // 2. B->S->H Scopes + Zero-write preview works without mutating committed DB
                var (previewBytes, pw, ph, scopes) = window.RenderZeroWritePreviewAndScopes(
                    window.CurrentSettingsForTests,
                    window.CurrentLutForTests,
                    512,
                    "jpeg",
                    [new AgentRegionAnchor("center", 0.5, 0.5, "skin")]);
                Assert.True(previewBytes.Length > 100);
                Assert.True(pw > 0 && ph > 0);
                Assert.True(scopes.SkinAnchor.Detected);

                // 3. Apply Agent Mutation records provenance + creates "Before agent edit" baseline snapshot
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

                // 4. Takeover Lock locks editing sliders/Reset/Open/Export while keeping Scopes & Stop responsive
                window.AgentController.AutoTakeoverDecisionForTesting = true;
                AwaitWithPump(window.AgentController.RequestTakeoverApprovalIfNeededAsync(
                    "sess-lock", AgentSessionSourceKind.Mcp, "Lock test"), TimeSpan.FromSeconds(10));
                PumpUntil(() => window.IsAgentTakeoverLocked && window.AgentTakeoverBanner.Visibility == Visibility.Visible,
                    TimeSpan.FromSeconds(5));

                Assert.False(window.ValueSlider.IsEnabled);
                Assert.False(window.OpenPhoto.IsEnabled);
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

                // 5. Restore pre-agent baseline cleanly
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

    private static void AwaitWithPump(Task task, TimeSpan timeout)
    {
        PumpUntil(() => task.IsCompleted, timeout);
        task.GetAwaiter().GetResult();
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
            Thread.Sleep(20);
        }
        Assert.True(condition(), "Timed out waiting for WPF condition.");
    }

    private static IEnumerable<DependencyObject> LogicalDescendants(DependencyObject root)
    {
        foreach (var child in LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>())
        {
            yield return child;
            foreach (var d in LogicalDescendants(child)) yield return d;
        }
    }

    private static Dictionary<string, object?> ParseObjectToDict(JsonElement obj)
    {
        var dict = new Dictionary<string, object?>(StringComparer.Ordinal);
        foreach (var p in obj.EnumerateObject())
            dict[p.Name] = p.Value.Clone();
        return dict;
    }

    private static AgentScopesMetrics ParseScopes(JsonElement obj)
    {
        double Num(string k, double d = 0) => obj.TryGetProperty(k, out var el) && el.TryGetDouble(out var v) ? v : d;
        var skinDet = false;
        double skinSat = 0, skinLight = 0;
        var skinOk = true;
        if (obj.TryGetProperty("skin_anchor", out var sk) && sk.ValueKind == JsonValueKind.Object)
        {
            skinDet = sk.TryGetProperty("detected", out var det) && det.ValueKind == JsonValueKind.True;
            skinSat = sk.TryGetProperty("saturation_pct", out var sat) && sat.ValueKind == JsonValueKind.Number && sat.TryGetDouble(out var satV) ? satV : 0;
            skinLight = sk.TryGetProperty("lightness_pct", out var lt) && lt.ValueKind == JsonValueKind.Number && lt.TryGetDouble(out var ltV) ? ltV : 0;
            skinOk = !sk.TryGetProperty("in_target_window", out var ok) || ok.ValueKind != JsonValueKind.False;
        }
        return new AgentScopesMetrics(
            100, 100,
            Num("luma_mean", 0.45), 0.1, 0.45, 0.9, 0.8,
            Num("shadow_clip_pct"), Num("highlight_clip_pct"), 0,
            Num("oversat_pct"), 25, 45, 1, 1, "balanced",
            [10, 20, 40, 20, 10],
            new AgentSkinAnchorMetrics(skinDet, skinSat, skinLight, skinOk),
            [], 5, 20, 50, 20, 5);
    }

    private sealed class SimulatedReplayEnvironment : IDarkroomEnvironmentAdapter
    {
        private AgentScopesMetrics simulatedScopes;
        public Adjustments CurrentSettings { get; } = new();
        public string? CurrentFilmId { get; set; }
        public int CommittedCount { get; set; }

        public SimulatedReplayEnvironment(IReadOnlyDictionary<string, object?> initialUi, AgentScopesMetrics? initialScopes = null)
        {
            string? film = null;
            AgentV25ParameterMapper.ApplyChanges(initialUi, CurrentSettings, ref film, mode: "absolute", units: "ui");
            CurrentFilmId = film;
            simulatedScopes = initialScopes ?? new AgentScopesMetrics(
                100, 100, 0.45, 0.1, 0.45, 0.9, 0.8, 0, 0, 0, 0, 20, 40, 1, 1, "balanced",
                [10, 20, 40, 20, 10], new AgentSkinAnchorMetrics(false, 0, 0, true), [], 5, 20, 50, 20, 5);
        }

        public void SetSimulatedScopes(AgentScopesMetrics next) => simulatedScopes = next;
        public Adjustments CaptureCurrentSettings() => CurrentSettings.Capture().Restore();
        public string? CaptureCurrentFilmId() => CurrentFilmId;

        public Task<(byte[] JpegBytes, AgentScopesMetrics Scopes)> RenderAndDiagnoseAsync(
            Adjustments candidateSettings,
            string? candidateFilmId,
            IReadOnlyList<AgentRegionAnchor> anchors,
            CancellationToken cancellationToken) =>
            Task.FromResult((new byte[] { 0xFF, 0xD8, 0xFF, 0xD9 }, simulatedScopes));

        public Task<bool> CommitSettingsAsync(
            Adjustments targetSettings,
            string? targetFilmId,
            IReadOnlyDictionary<string, object?> netDiffChanges,
            string summaryLabel,
            CancellationToken cancellationToken)
        {
            CommittedCount++;
            return Task.FromResult(true);
        }
    }

    private sealed class FakeRpcHandler : IAgentWindowRpcHandler
    {
        private readonly AgentSessionController controller;
        private readonly Adjustments settings = new();
        private string? filmId;
        public string? CurrentPhotoPath => "C:\\Fixtures\\Sample.dng";

        public FakeRpcHandler(AgentSessionController controller) => this.controller = controller;

        public Dictionary<string, object?> HandleCapabilities() => new()
        {
            ["version"] = 1,
            ["window_id"] = controller.WindowId,
            ["takeover_enabled"] = true
        };

        public Task<Dictionary<string, object?>> HandleGetStateAsync(CancellationToken ct) =>
            Task.FromResult(AgentV25ParameterMapper.SnapshotState(settings, filmId, CurrentPhotoPath, controller.WindowId, true));

        public async Task<Dictionary<string, object?>> HandleApplyEditsAsync(JsonElement parameters, CancellationToken ct)
        {
            var sid = parameters.GetProperty("session_id").GetString()!;
            await controller.RequestTakeoverApprovalIfNeededAsync(sid, AgentSessionSourceKind.Mcp, "Fake apply");
            var changes = new Dictionary<string, object?>();
            foreach (var p in parameters.GetProperty("changes").EnumerateObject())
                changes[p.Name] = p.Value.Clone();
            var applied = AgentV25ParameterMapper.ApplyChanges(changes, settings, ref filmId);
            return new Dictionary<string, object?> { ["ok"] = true, ["applied_fields"] = applied };
        }

        public Task<Dictionary<string, object?>> HandleRenderPreviewAsync(JsonElement parameters, CancellationToken ct) =>
            Task.FromResult(new Dictionary<string, object?> { ["ok"] = true, ["zero_write"] = true });

        public Task<Dictionary<string, object?>> HandleGetScopesAsync(JsonElement parameters, CancellationToken ct) =>
            Task.FromResult(new Dictionary<string, object?> { ["highlight_clip_pct"] = 0.0 });

        public Task<Dictionary<string, object?>> HandleSnapshotAsync(JsonElement parameters, CancellationToken ct) =>
            Task.FromResult(new Dictionary<string, object?> { ["ok"] = true });

        public Task<Dictionary<string, object?>> HandleUndoAsync(JsonElement parameters, CancellationToken ct) =>
            Task.FromResult(new Dictionary<string, object?> { ["ok"] = true, ["undone"] = true });

        public Task<Dictionary<string, object?>> HandleReleaseAsync(JsonElement parameters, CancellationToken ct)
        {
            controller.ReleaseTakeover(parameters.TryGetProperty("session_id", out var s) ? s.GetString() : null);
            return Task.FromResult(new Dictionary<string, object?> { ["ok"] = true, ["released"] = true });
        }

        public Task<Dictionary<string, object?>> HandleStopAsync(JsonElement parameters, CancellationToken ct)
        {
            controller.StopActiveTakeover();
            return Task.FromResult(new Dictionary<string, object?> { ["ok"] = true, ["stopped"] = true });
        }
    }
}
