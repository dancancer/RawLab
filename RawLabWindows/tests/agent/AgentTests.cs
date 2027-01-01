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

            await controller.RequestTakeoverApprovalIfNeededAsync("ext-1", AgentSessionSourceKind.Mcp, "MCP Client");
            Assert.True(controller.IsTakeoverLocked);

            var busyExt = await Assert.ThrowsAsync<AgentRpcException>(() =>
                controller.RequestTakeoverApprovalIfNeededAsync("ext-2", AgentSessionSourceKind.Cli, "CLI"));
            Assert.Equal(AgentIpcErrorCode.Busy, busyExt.Code);

            var busyNative = Assert.Throws<AgentRpcException>(() =>
                controller.BeginNativeAssistantSession("asst-1", "Assistant"));
            Assert.Equal(AgentIpcErrorCode.Busy, busyNative.Code);

            controller.StopActiveTakeover();
            Assert.False(controller.IsTakeoverLocked);
            Assert.True(controller.IsSessionRevoked("ext-1"));
            var revoked = Assert.Throws<AgentRpcException>(() => controller.ThrowIfRevoked("ext-1"));
            Assert.Equal(AgentIpcErrorCode.UserRevoked, revoked.Code);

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
            Assert.Equal(1, discJson.GetProperty("version").GetInt32());
            Assert.True(discJson.GetProperty("pid").GetInt32() > 0);
            Assert.Equal("win-e2e-01", discJson.GetProperty("window_id").GetString());
            Assert.True(discJson.TryGetProperty("active_photo_path", out var activePathEl));
            Assert.Equal(handler.CurrentPhotoPath, activePathEl.GetString());
            Assert.True(discJson.GetProperty("started_at_ms").GetInt64() >= 0);
            var token = discJson.GetProperty("token").GetString()!;
            Assert.True(token.Length >= 32);
            var endpoint = discJson.GetProperty("endpoint").GetString()!;
            Assert.StartsWith(@"\\.\pipe\RawLab-Agent-v1-", endpoint, StringComparison.Ordinal);

            using var client = new NamedPipeClientStream(".", server.PipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
            await client.ConnectAsync(5000);
            using var reader = new StreamReader(client, new UTF8Encoding(false), leaveOpen: true);
            await using var writer = new StreamWriter(client, new UTF8Encoding(false), leaveOpen: true) { AutoFlush = true, NewLine = "\n" };

            await writer.WriteLineAsync(JsonSerializer.Serialize(new
            {
                jsonrpc = "2.0",
                id = 1,
                method = "capabilities",
                @params = new { }
            }));
            var unauthResp = JsonDocument.Parse((await reader.ReadLineAsync())!).RootElement;
            var unauthErr = unauthResp.GetProperty("error");
            Assert.Equal(-32011, unauthErr.GetProperty("code").GetInt32());
            Assert.Equal("permission_denied", unauthErr.GetProperty("data").GetProperty("reason").GetString());
            Assert.Equal("win-e2e-01", unauthErr.GetProperty("data").GetProperty("window_id").GetString());

            settings.IpcTakeoverEnabled = false;
            await writer.WriteLineAsync(JsonSerializer.Serialize(new
            {
                jsonrpc = "2.0",
                id = 10,
                method = "capabilities",
                @params = new { _auth = new { token } }
            }));
            var disabledResp = JsonDocument.Parse((await reader.ReadLineAsync())!).RootElement;
            Assert.Equal(-32011, disabledResp.GetProperty("error").GetProperty("code").GetInt32());
            Assert.Equal("permission_denied", disabledResp.GetProperty("error").GetProperty("data").GetProperty("reason").GetString());
            settings.IpcTakeoverEnabled = true;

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
    [Trait("Category", "Native")]
    [Trait("Suite", "default")]
    public void SharedScopeMetricsFixture_CoreDerivationMatchesEveryWireField()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be loadable for the shared scope fixture.");
        var fixturePath = Path.Combine(FindRepoRoot(), "Shared", "fixtures", "agent-scope-metrics-v1.json");
        using var doc = JsonDocument.Parse(File.ReadAllText(fixturePath));
        var cases = doc.RootElement.GetProperty("cases").EnumerateArray().ToList();
        Assert.True(cases.Count >= 9, "shared scope fixture lost cases");

        static float F(JsonElement obj, string key) =>
            obj.TryGetProperty(key, out var v) ? (float)v.GetDouble() : 0f;

        foreach (var testCase in cases)
        {
            var id = testCase.GetProperty("id").GetString()!;
            var d = testCase.GetProperty("diagnosis");
            var diag = Native.BshDiagnosis.Create();
            diag.WhiteBlowoutPct = F(d, "white_blowout_pct");
            diag.ChannelClipHighAnyPct = F(d, "channel_clip_high_any_pct");
            diag.ShadowCrushPct = F(d, "shadow_crush_pct");
            diag.MeltingSaturationPct = F(d, "melting_saturation_pct");
            diag.MeanLuma01 = F(d, "mean_luma_0_1");
            var o = d.GetProperty("hsl_orange");
            diag.HslChannel1 = new Native.BshHslChannelStats
            {
                CoveragePct = F(o, "coverage_pct"),
                MeanHueDeg = F(o, "mean_hue_deg"),
                MeanSatPct = F(o, "mean_sat_pct"),
                MeanBrightnessPct = F(o, "mean_brightness_pct"),
                Active = o.GetProperty("active").GetInt32()
            };

            var anchors = new List<(AgentAnchorSampleMetrics Sample, bool IsSkin, int ProbeIndex)>();
            foreach (var a in testCase.GetProperty("anchors").EnumerateArray())
            {
                anchors.Add((new AgentAnchorSampleMetrics(
                    $"anchor_{anchors.Count + 1}", 0.5, 0.5,
                    a.GetProperty("luma").GetDouble(),
                    a.GetProperty("hue_deg").GetDouble(),
                    a.GetProperty("saturation_pct").GetDouble(),
                    a.GetProperty("brightness_pct").GetDouble(),
                    [0, 0, 0], "orange"),
                    a.GetProperty("kind").GetString() == "skin",
                    anchors.Count));
            }

            uint[]? rgbBins = null;
            if (testCase.GetProperty("rgb_bins").ValueKind == JsonValueKind.Object)
            {
                rgbBins = new uint[768];
                var channels = new[] { "r", "g", "b" };
                for (var ch = 0; ch < 3; ch++)
                {
                    foreach (var bin in testCase.GetProperty("rgb_bins").GetProperty(channels[ch]).EnumerateObject())
                        rgbBins[ch * 256 + int.Parse(bin.Name)] = bin.Value.GetUInt32();
                }
            }

            var wire = AgentBshAnalyzer.DeriveMetrics(diag, 1, 1, anchors, rgbBins).ToDictionary();
            var expected = testCase.GetProperty("expected");
            foreach (var key in new[] { "highlight_clip_pct", "shadow_clip_pct", "oversat_pct", "luma_mean", "channel_clip_high_any_pct" })
            {
                var want = expected.GetProperty(key).GetDouble();
                var got = Convert.ToDouble(wire[key]);
                Assert.True(want == got, $"{id}: {key} expected {want}, got {got}");
            }

            var skin = Assert.IsType<Dictionary<string, object?>>(wire["skin_anchor"]);
            foreach (var prop in expected.GetProperty("skin_anchor").EnumerateObject())
            {
                Assert.True(skin.ContainsKey(prop.Name), $"{id}: skin_anchor.{prop.Name} missing");
                var got = skin[prop.Name];
                switch (prop.Value.ValueKind)
                {
                    case JsonValueKind.Null:
                        Assert.True(got is null, $"{id}: skin_anchor.{prop.Name} expected null, got {got}");
                        break;
                    case JsonValueKind.True:
                    case JsonValueKind.False:
                        Assert.True(got is bool b && b == prop.Value.GetBoolean(), $"{id}: skin_anchor.{prop.Name} expected {prop.Value}, got {got}");
                        break;
                    case JsonValueKind.String:
                        Assert.True(got is string str && str == prop.Value.GetString(), $"{id}: skin_anchor.{prop.Name} expected {prop.Value}, got {got}");
                        break;
                    default:
                        Assert.True(got is not null && Convert.ToDouble(got) == prop.Value.GetDouble(),
                            $"{id}: skin_anchor.{prop.Name} expected {prop.Value}, got {got}");
                        break;
                }
            }

            var hist = expected.GetProperty("histogram");
            var expectedBins = new int[hist.GetProperty("bin_count").GetInt32()];
            foreach (var bin in hist.GetProperty("nonzero").EnumerateObject())
                expectedBins[int.Parse(bin.Name)] = bin.Value.GetInt32();
            var gotBins = Assert.IsAssignableFrom<IEnumerable<int>>(wire["histogram"]).ToArray();
            Assert.True(expectedBins.SequenceEqual(gotBins), $"{id}: histogram differs (got {gotBins.Length} bins)");
        }
    }

    [Fact]
    [Trait("Category", "Native")]
    [Trait("Suite", "default")]
    public void ScopeAnchorIndex_KeepsCallerProbeIndexAfterFailedProbe()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be loadable for probe sampling.");
        const int size = 16;
        var rgba = new byte[size * size * 4];
        for (var i = 0; i < rgba.Length; i += 4)
        {
            rgba[i] = 166;
            rgba[i + 1] = 132;
            rgba[i + 2] = 108;
            rgba[i + 3] = 255;
        }
        var anchors = new[]
        {
            new AgentRegionAnchor("probe_failed", double.NaN, 0.5),
            new AgentRegionAnchor("probe_skin", 0.5, 0.5)
        };

        var metrics = AgentBshAnalyzer.DiagnoseRgba8(rgba, size, size, size * 4, null, anchors);

        Assert.Single(metrics.Anchors);
        Assert.Equal("probe_sample", metrics.SkinAnchor.Source);
        Assert.Equal(1, metrics.SkinAnchor.AnchorIndex);
        Assert.Equal("probe_skin", metrics.SkinAnchor.Label);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void AgentPolicy_MatchesSharedSpecAndConvergenceBoundaries()
    {
        var specPath = Path.Combine(FindRepoRoot(), "Shared", "specs", "agent-policy-v1.json");
        using var doc = JsonDocument.Parse(File.ReadAllText(specPath));
        var root = doc.RootElement;
        var conv = root.GetProperty("convergence_policy");
        var triggers = conv.GetProperty("triggers");

        var expectedRadius = root.GetProperty("probe_radius_norm").GetDouble();
        var expectedMaxPlan = conv.GetProperty("nominal_max_plan_steps").GetInt32();
        var expectedMaxConv = conv.GetProperty("max_auto_convergence_steps").GetInt32();
        var expectedHi = triggers.GetProperty("highlight_clip_pct_gt").GetDouble();
        var expectedSat = triggers.GetProperty("oversat_pct_gt").GetDouble();

        Assert.Equal(expectedRadius, AgentPolicy.ProbeRadiusNorm);
        Assert.Equal(expectedRadius, new AgentRegionAnchor("p", 0.5, 0.5).RadiusNorm);
        Assert.Equal(expectedMaxPlan, DarkroomAgentOrchestrator.MaxReasoningSteps);
        Assert.Equal(expectedMaxConv, DarkroomAgentOrchestrator.MaxConvergencePasses);
        Assert.Equal(expectedHi, AgentPolicy.HighlightClipThresholdPct);
        Assert.Equal(expectedSat, AgentPolicy.OversatThresholdPct);

        AgentScopesMetrics MakeScopes(double hi, double sat) => new(
            Width: 1, Height: 1, MeanLuma01: 0.5, LumaP05: 0.1, LumaP50: 0.5, LumaP95: 0.9,
            DynamicSpread: 0.8, ShadowCrushPct: 0.0, HighlightClipPct: hi,
            ChannelClipHighAnyPct: 0.0, OversatPct: sat, MeanSatPct: 10.0, P95SatPct: 20.0,
            ROverG: 1.0, BOverG: 1.0, CastHint: "balanced", Histogram: [],
            SkinAnchor: new AgentSkinAnchorMetrics(false, 0, 0, true), Anchors: [],
            BlacksPct: 0, ShadowsPct: 0, MidtonesPct: 100, LightsPct: 0, HighlightsPct: 0);

        Assert.False(MakeScopes(expectedHi, expectedSat).HasRemainingAnomaly);
        Assert.True(MakeScopes(expectedHi + 0.01, expectedSat).HasRemainingAnomaly);
        Assert.True(MakeScopes(expectedHi, expectedSat + 0.01).HasRemainingAnomaly);
    }

    [Fact]
    [Trait("Category", "Native")]
    [Trait("Suite", "default")]
    public void ScopeProbe_UsesCanonicalCoreRadiusAndLuma()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be loadable for probe sampling.");
        const int size = 401;
        var rgba = new byte[size * size * 4];
        for (var y = 0; y < size; y++)
        {
            for (var x = 0; x < size; x++)
            {
                var off = (y * size + x) * 4;
                var inCenter3x3 = x >= 199 && x <= 201 && y >= 199 && y <= 201;
                rgba[off + 0] = 0;
                rgba[off + 1] = inCenter3x3 ? (byte)255 : (byte)0;
                rgba[off + 2] = inCenter3x3 ? (byte)0 : (byte)255;
                rgba[off + 3] = 255;
            }
        }

        var metrics = AgentBshAnalyzer.DiagnoseRgba8(
            rgba, size, size, size * 4, null,
            [new AgentRegionAnchor("center_skin", 0.5, 0.5, "skin")]);

        var sample = Assert.Single(metrics.Anchors);
        var expectedLuma = 0.7152 * (9.0 / 169.0) + 0.0722 * (160.0 / 169.0);
        Assert.Equal("blue", sample.NearestHslChannel);
        Assert.InRange(Math.Abs(sample.Luma - expectedLuma), 0.0, 1e-6);
        Assert.Equal("explicit_anchor", metrics.SkinAnchor.Source);
        Assert.Equal(0, metrics.SkinAnchor.AnchorIndex);
    }

    [Fact]
    [Trait("Category", "Native")]
    [Trait("Suite", "default")]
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
            var committedHistory = new Stack<SavedEdit>();
            var initialSaved = new SavedEdit(
                OriginalIdentity.Read(Path.Combine(FindRepoRoot(), "lutools", "tests", "fixtures", "bayer-demosaic.dng")),
                env.CurrentSettings.Capture(),
                env.CurrentFilmId);
            var lastSourceKind = "";

            foreach (var turn in turns)
            {
                var action = turn.GetProperty("action").GetString()!;
                if (action == "render_preview")
                {
                    var rawOv = turn.GetProperty("adjustments_override");
                    var ov = rawOv.TryGetProperty("changes", out var ovCh) ? ParseObjectToDict(ovCh) : ParseObjectToDict(rawOv);
                    var ovUnits = rawOv.TryGetProperty("units", out var uElOv) ? uElOv.GetString()! : "ui";
                    var zeroWrite = !turn.TryGetProperty("expect_zero_write", out var zw) || zw.GetBoolean();
                    Assert.True(zeroWrite, $"{caseId}: render_preview must be zero-write");
                    var beforeCommitted = env.CommittedCount;
                    var beforeNotify = env.NotifyCount;
                    var previewSettings = env.CaptureCurrentSettings();
                    string? previewFilm = null;
                    AgentV25ParameterMapper.ApplyChanges(ov, previewSettings, ref previewFilm, mode: "diff", units: ovUnits);
                    if (turn.TryGetProperty("post_scopes", out var ps))
                        env.SetSimulatedScopes(ParseScopes(ps));
                    Assert.Equal(beforeCommitted, env.CommittedCount);
                    Assert.Equal(beforeNotify, env.NotifyCount);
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
                    var isConvergenceTurn = turn.TryGetProperty("is_convergence_step", out var convEl) && convEl.GetBoolean();
                    if (isConvergenceTurn)
                        convergenceExecuted++;

                    var curUi = AgentV25ParameterMapper.SnapshotUIState(env.CurrentSettings, env.CurrentFilmId);
                    var report = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(
                        changes, mode, curUi, isHdrEditing: false);
                    clampedOrScrubbed.AddRange(report.ClampedFields);
                    clampedOrScrubbed.AddRange(report.ScrubbedFields);

                    var jump = AgentV25ParameterMapper.CheckLargeJump(report.SanitizedChanges, mode, env.CurrentSettings);
                    if (jump.RequiresConfirmation && !confirmLargeJump)
                    {
                        Assert.True(turn.TryGetProperty("expect_error", out var expErr), $"{caseId}: expected jump confirmation error");
                        Assert.Equal(-32013, expErr.GetProperty("jsonrpc_code").GetInt32());
                        Assert.Equal("jump_confirmation_required", expErr.GetProperty("reason").GetString());
                        continue;
                    }

                    if (baselineSnapshotsCreated == 0)
                    {
                        baselineSnapshotsCreated = 1;
                        committedHistory.Push(initialSaved);
                    }

                    var film = env.CurrentFilmId;
                    AgentV25ParameterMapper.ApplyChanges(changes, env.CurrentSettings, ref film, mode: mode, units: units);
                    env.CurrentFilmId = film;
                    env.CommittedCount++;
                    env.NotifyCount++;
                    if (turn.TryGetProperty("provenance", out var provEl) &&
                        provEl.TryGetProperty("source_kind", out var skEl))
                    {
                        lastSourceKind = skEl.GetString() ?? "";
                    }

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

            if (expected.TryGetProperty("convergence_steps_executed", out var expConv))
                Assert.Equal(expConv.GetInt32(), convergenceExecuted);

            if (expected.TryGetProperty("final_source_kind", out var expSrcKind))
                Assert.Equal(expSrcKind.GetString(), lastSourceKind);

            if (expected.TryGetProperty("zero_write_preview_notify_delta", out var expNotifyDelta))
                Assert.Equal(0, expNotifyDelta.GetInt32());

            if (expected.TryGetProperty("undo_steps_to_initial", out var expUndoSteps))
            {
                Assert.Equal(1, expUndoSteps.GetInt32());
                var baseline = committedHistory.Pop();
                var restored = baseline.Settings.Restore();
                Assert.Equal(initialSaved.Settings.Restore()[Parameter.Exposure], restored[Parameter.Exposure], 4);
                if (expected.TryGetProperty("undo_reverts_mask_stack_v1", out var expRevertMasks) && expRevertMasks.GetBoolean())
                {
                    Assert.True(env.CurrentSettings.LocalMasks.Layers.Count > 0);
                    Assert.Empty(restored.LocalMasks.Layers);
                }
            }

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

    [Fact]
    [Trait("Category", "Model")]
    public void DarkroomSkillGuideAndSettingsPersistenceWork()
    {
        Assert.Equal(7, DarkroomSkillProfile.All.Count);
        Assert.Equal(DarkroomSkillProfile.MonochromeZen, DarkroomSkillGuide.InferEffectiveProfile("auto", "黑白禅意风光"));
        Assert.Equal(DarkroomSkillProfile.NightCinema, DarkroomSkillGuide.InferEffectiveProfile("auto", "Night neon cyberpunk"));
        Assert.Equal(DarkroomSkillProfile.JapaneseAiry, DarkroomSkillGuide.InferEffectiveProfile("auto", "日系青空通透"));
        Assert.Equal(DarkroomSkillProfile.AnalogFilm, DarkroomSkillGuide.InferEffectiveProfile("auto", "Vintage Portra film"));
        Assert.Equal(DarkroomSkillProfile.PortraitSkin, DarkroomSkillGuide.InferEffectiveProfile("auto", "Soft portrait skin"));
        Assert.Equal(DarkroomSkillProfile.LandscapeDepth, DarkroomSkillGuide.InferEffectiveProfile("auto", "雪山日落"));
        Assert.Equal(
            DarkroomSkillProfile.PortraitSkin,
            DarkroomSkillGuide.InferEffectiveProfile("auto", "fix lighting", [new AgentRegionAnchor("a1", 0.5, 0.5, "skin")]));
        Assert.Equal(DarkroomSkillProfile.NightCinema, DarkroomSkillGuide.InferEffectiveProfile("night_cinema", "portrait"));

        var md = "---\nname: test\n---\n\n# Custom Tone\nKeep toe grounded.";
        Assert.Equal("# Custom Tone\nKeep toe grounded.", DarkroomSkillGuide.StripYamlFrontmatter(md));
        var prompt = DarkroomSkillGuide.BuildSystemPrompt(DarkroomSkillProfile.PortraitSkin, "portrait", null, md, isConvergence: true);
        Assert.Contains("CORE B->S->H DARKROOM RULES", prompt);
        Assert.Contains("SCENE PROFILE [portrait_skin]", prompt);
        Assert.Contains("# Custom Tone", prompt);
        Assert.DoesNotContain("name: test", prompt);
        Assert.Contains("CONVERGENCE PASS", prompt);

        var tempDir = Path.Combine(Path.GetTempPath(), "rawlab-win-skill-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempDir);
        try
        {
            var badPath = Path.Combine(tempDir, "bad.md");
            File.WriteAllBytes(badPath, [0x23, 0x20, 0x00, 0x61]);
            Assert.Throws<InvalidDataException>(() => DarkroomSkillGuide.LoadCustomSkillMarkdown(badPath));

            var goodPath = Path.Combine(tempDir, "good.md");
            File.WriteAllText(goodPath, md);
            var store = new DarkroomAgentSettingsStore(tempDir, new InMemoryAgentSecretStore());
            store.SkillProfile = DarkroomSkillProfile.JapaneseAiry;
            store.CustomSkillPath = goodPath;

            var reloaded = new DarkroomAgentSettingsStore(tempDir, new InMemoryAgentSecretStore());
            Assert.Equal(DarkroomSkillProfile.JapaneseAiry, reloaded.SkillProfile);
            Assert.Equal(goodPath, reloaded.CustomSkillPath);
            Assert.Contains("Keep toe grounded.", reloaded.LoadActiveCustomSkillMarkdown());
        }
        finally
        {
            try { Directory.Delete(tempDir, recursive: true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Native")]
    [Trait("Suite", "default")]
    public void V25AdvancedMapperRoundTripsAndScrubsInvalidEnums()
    {
        var settings = new Adjustments();
        string? filmId = null;
        var changes = new Dictionary<string, object?>
        {
            ["color.calibration.red_hue"] = 12.0,
            ["color.calibration.blue_saturation"] = 18.0,
            ["color.grading.shadows"] = new Dictionary<string, object?> { ["hue"] = 212.0, ["saturation"] = 14.0, ["luminance"] = -4.0 },
            ["color.grading.global"] = new Dictionary<string, object?> { ["hue"] = 42.0, ["saturation"] = 6.0, ["luminance"] = 2.0 },
            ["color.grading.blending"] = 12.0,
            ["color.grading.balance"] = -12.0,
            ["light.curve.apply_to_luminosity"] = true,
            ["light.curve.parametric"] = new Dictionary<string, object?> { ["highlights"] = -18.0, ["shadows"] = 16.0, ["split_shadow"] = 0.22, ["split_midtone"] = 0.50, ["split_highlight"] = 0.78 },
            ["color.point_color"] = new Dictionary<string, object?>
            {
                ["swatches"] = new[]
                {
                    new Dictionary<string, object?> { ["src_hue"] = 24.0, ["src_saturation"] = 0.32, ["src_luminance"] = 0.65, ["variance"] = 22.0 }
                }
            },
            ["color.selective_color"] = new Dictionary<string, object?>
            {
                ["method"] = "relative",
                ["bands"] = new Dictionary<string, object?>
                {
                    ["whites"] = new Dictionary<string, object?> { ["yellow"] = 4.0 },
                    ["blacks"] = new Dictionary<string, object?> { ["cyan"] = 3.0 }
                }
            },
            ["color.bw.enabled"] = true,
            ["color.bw.mixer"] = new Dictionary<string, object?> { ["blue"] = -45.0, ["orange"] = 18.0 },
            ["effects.grain.tone_curve"] = "negative_asymmetric",
            ["effects.grain.format_preset"] = "135",
            ["effects.halation.amount"] = 16.0,
            ["effects.bloom.amount"] = 10.0,
            ["geometry.lens.defringe_purple_amount"] = 4.0,
            ["local.masks"] = new[]
            {
                new Dictionary<string, object?>
                {
                    ["id"] = "mist-1",
                    ["name"] = "Mist Band",
                    ["components"] = new object[]
                    {
                        new Dictionary<string, object?> { ["kind"] = "luminance_range", ["low"] = 0.55, ["high"] = 0.95 },
                        new Dictionary<string, object?> { ["kind"] = "low_sat_protect", ["op"] = "subtract", ["threshold"] = 0.3, ["strength"] = 80.0 }
                    },
                    ["adjustments"] = new Dictionary<string, object?> { ["dehaze"] = 12.0, ["highlights"] = -20.0 }
                }
            }
        };

        var curUi = AgentV25ParameterMapper.SnapshotUIState(settings, filmId);
        var badReport = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(
            new Dictionary<string, object?> { ["effects.grain.tone_curve"] = "bogus_curve", ["effects.grain.format_preset"] = "70mm" },
            "diff", curUi, isHdrEditing: false);
        Assert.Contains("effects.grain.tone_curve", badReport.ScrubbedFields);
        Assert.Contains("effects.grain.format_preset", badReport.ScrubbedFields);

        var applied = AgentV25ParameterMapper.ApplyChanges(changes, settings, ref filmId, mode: "diff", units: "ui");
        Assert.Contains("color.calibration.red_hue", applied);
        Assert.Contains("color.point_color", applied);
        Assert.Contains("color.selective_color", applied);
        Assert.Contains("color.bw.mixer", applied);
        Assert.Contains("local.masks", applied);

        Assert.Equal(12.0, settings.Calibration.RedHue);
        Assert.Equal(18.0, settings.Calibration.BlueSaturation);
        Assert.Equal(212.0, settings.ColorGrading.Shadows.Hue);
        Assert.Equal(-4.0, settings.ColorGrading.Shadows.Luminance);
        Assert.Equal(6.0, settings.ColorGrading.Global.Saturation);
        Assert.Equal(62.0, settings.ColorGrading.Blending);
        Assert.Equal(-12.0, settings.ColorGrading.Balance);
        Assert.True(settings.Curve.ApplyToLuminosity);
        Assert.Equal(-18.0, settings.Curve.Parametric.Highlights);
        Assert.Single(settings.PointColor.Swatches);
        Assert.Equal(22.0, settings.PointColor.Swatches[0].Variance);
        Assert.Equal(4.0, settings.SelectiveColor.Bands.Whites.Yellow);
        Assert.Equal(3.0, settings.SelectiveColor.Bands.Blacks.Cyan);
        Assert.True(settings.BwMixer.Enabled);
        Assert.Equal(-45.0, settings.BwMixer.Mixer.Blue);
        Assert.Equal(GrainToneCurve.NegativeAsymmetric, settings.Effects.GrainToneCurve);
        Assert.Equal(GrainFormatPreset.Film135, settings.Effects.GrainFormatPreset);
        Assert.Equal(16.0, settings.FilmOptics.HalationAmount);
        Assert.Equal(10.0, settings.FilmOptics.BloomAmount);
        Assert.Equal(4.0, settings.Lens.DefringePurpleAmount);
        Assert.Single(settings.LocalMasks.Layers);
        Assert.Equal(2, settings.LocalMasks.Layers[0].Components.Count);
        Assert.Equal(LocalMaskComponentKind.LuminanceRange, settings.LocalMasks.Layers[0].Components[0].Kind);
        Assert.Equal(LocalMaskComponentKind.LowSatProtect, settings.LocalMasks.Layers[0].Components[1].Kind);

        var snap = AgentV25ParameterMapper.SnapshotUIState(settings, filmId);
        Assert.Equal("negative_asymmetric", snap["effects.grain.tone_curve"]);
        Assert.Equal("135", snap["effects.grain.format_preset"]);
        Assert.Equal(true, snap["light.curve.apply_to_luminosity"]);
        Assert.Equal(true, snap["color.bw.enabled"]);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void DeepSeekUrlNormalizationAndThinkBlockStrippingWork()
    {
        Assert.Equal("https://api.deepseek.com/v1/chat/completions", HttpAgentVlmClient.NormalizeOpenAiChatUrl("https://api.deepseek.com"));
        Assert.Equal("https://api.deepseek.com/v1/chat/completions", HttpAgentVlmClient.NormalizeOpenAiChatUrl("https://api.deepseek.com/"));
        Assert.Equal("https://api.deepseek.com/v1/chat/completions", HttpAgentVlmClient.NormalizeOpenAiChatUrl("https://api.deepseek.com/v1"));
        Assert.Equal("https://api.deepseek.com/v1/chat/completions", HttpAgentVlmClient.NormalizeOpenAiChatUrl("https://api.deepseek.com/v1/chat/completions"));
        Assert.Equal("http://127.0.0.1:11434/v1/chat/completions", HttpAgentVlmClient.NormalizeOpenAiChatUrl("http://127.0.0.1:11434/v1/"));
        Assert.True(HttpAgentVlmClient.IsReasoningOpenAiModel("deepseek-reasoner"));
        Assert.False(HttpAgentVlmClient.IsReasoningOpenAiModel("deepseek-chat"));
        Assert.True(HttpAgentVlmClient.IsTextOnlyImageRejection(System.Net.HttpStatusCode.BadRequest, "image_url unsupported"));
        Assert.False(HttpAgentVlmClient.IsTextOnlyImageRejection(System.Net.HttpStatusCode.Unauthorized, "invalid key"));

        var parsed = HttpAgentVlmClient.ParsePlannerJson(
            "<think>\nrough draft {\"wrong\": true}\n</think>\n```json\n{\"reasoning\":\"recover sky\",\"mode\":\"diff\",\"done\":true,\"changes\":{\"light.highlights\":-30}}\n```");
        Assert.Equal("recover sky", parsed.Reasoning);
        Assert.True(parsed.Done);
        Assert.True(parsed.Changes.ContainsKey("light.highlights"));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void DiffModeDisambiguatesAbsoluteKelvinAndThresholdTargets()
    {
        var current = new Dictionary<string, object?>
        {
            ["color.white_balance.temperature_kelvin"] = 6046.0,
            ["effects.halation.threshold"] = 75.0,
            ["effects.bloom.threshold"] = 70.0,
            ["detail.sharpening.masking"] = 72.0
        };
        var report = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(
            new Dictionary<string, object?>
            {
                ["color.white_balance.temperature_kelvin"] = 6350.0,
                ["effects.halation.threshold"] = 76.0,
                ["effects.bloom.threshold"] = 72.0,
                ["detail.sharpening.masking"] = 72.0
            },
            mode: "diff",
            currentUiState: current,
            isHdrEditing: false);

        Assert.Empty(report.ClampedFields);
        Assert.Equal(304.0, Convert.ToDouble(report.SanitizedChanges["color.white_balance.temperature_kelvin"]), 4);
        Assert.Equal(1.0, Convert.ToDouble(report.SanitizedChanges["effects.halation.threshold"]), 4);
        Assert.Equal(2.0, Convert.ToDouble(report.SanitizedChanges["effects.bloom.threshold"]), 4);
        Assert.Equal(0.0, Convert.ToDouble(report.SanitizedChanges["detail.sharpening.masking"]), 4);

        var deltaReport = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(
            new Dictionary<string, object?>
            {
                ["color.white_balance.temperature_kelvin"] = 700.0,
                ["effects.halation.threshold"] = -8.0,
                ["effects.bloom.threshold"] = 120.0
            },
            mode: "diff",
            currentUiState: current,
            isHdrEditing: false);
        Assert.Equal(700.0, Convert.ToDouble(deltaReport.SanitizedChanges["color.white_balance.temperature_kelvin"]), 4);
        Assert.Equal(-8.0, Convert.ToDouble(deltaReport.SanitizedChanges["effects.halation.threshold"]), 4);
        Assert.Contains("effects.bloom.threshold", deltaReport.ClampedFields);

        // Large positive Kelvin warming (> +2000K) must not be double-disambiguated when applying already-sanitized deltas.
        var wbSettings = new Adjustments();
        wbSettings.Set(Parameter.Temperature, 5332.0);
        string? wbFilm = null;
        var warmReport = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(
            new Dictionary<string, object?> { ["color.white_balance.temperature_kelvin"] = 9750.0 },
            mode: "diff",
            currentUiState: new Dictionary<string, object?> { ["color.white_balance.temperature_kelvin"] = 5332.0 },
            isHdrEditing: false);
        Assert.Equal(4418.0, Convert.ToDouble(warmReport.SanitizedChanges["color.white_balance.temperature_kelvin"]), 4);
        AgentV25ParameterMapper.ApplyChanges(
            warmReport.SanitizedChanges,
            wbSettings,
            ref wbFilm,
            mode: "diff",
            units: "ui",
            disambiguateDiffTargets: false);
        Assert.Equal(9750.0, wbSettings[Parameter.Temperature], 2);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void GeometryV25MapperAndCropDiffDisambiguationWork()
    {
        var settings = new Adjustments();
        string? filmId = null;

        var applied = AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?>
            {
                ["geometry.straighten_degrees"] = 24.5,
                ["geometry.perspective.horizontal"] = 15.0,
                ["geometry.perspective.vertical"] = -25.0,
                ["geometry.crop.x"] = 28.0,
                ["geometry.crop.y"] = 5.0,
                ["geometry.crop.width"] = 72.0,
                ["geometry.crop.height"] = -10.0,
                ["geometry.flip_horizontal"] = true
            },
            settings,
            ref filmId,
            mode: "diff",
            units: "ui");

        Assert.Contains("geometry.straighten_degrees", applied);
        Assert.Contains("geometry.crop.width", applied);
        Assert.Equal(24.5, settings.Geometry.StraightenDegrees, 3);
        Assert.Equal(0.15, settings.Geometry.PerspectiveHorizontal, 4);
        Assert.Equal(-0.25, settings.Geometry.PerspectiveVertical, 4);
        Assert.Equal(0.28, settings.Geometry.CropX, 4);
        Assert.Equal(0.05, settings.Geometry.CropY, 4);
        Assert.Equal(0.72, settings.Geometry.CropWidth, 4);
        Assert.Equal(0.90, settings.Geometry.CropHeight, 4);
        Assert.True(settings.Geometry.FlipHorizontal);
        _ = settings.Geometry.NativeConfig();

        var snap = AgentV25ParameterMapper.SnapshotUIState(settings, filmId);
        Assert.Equal(24.5, Convert.ToDouble(snap["geometry.straighten_degrees"]), 3);
        Assert.Equal(72.0, Convert.ToDouble(snap["geometry.crop.width"]), 3);
        Assert.Equal(-25.0, Convert.ToDouble(snap["geometry.perspective.vertical"]), 3);

        // Reset full-frame crop in absolute mode without stale CropX clamping.
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?>
            {
                ["geometry.crop.x"] = 0.0,
                ["geometry.crop.y"] = 0.0,
                ["geometry.crop.width"] = 100.0,
                ["geometry.crop.height"] = 100.0
            },
            settings,
            ref filmId,
            mode: "absolute",
            units: "ui");
        Assert.Equal(0.0, settings.Geometry.CropX, 4);
        Assert.Equal(1.0, settings.Geometry.CropWidth, 4);

        // Mode replace without geometry fields preserves user geometry (crop/straighten/flip/turns).
        var geoBeforeReplace = settings.Geometry;
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["light.exposure"] = 0.25 },
            settings,
            ref filmId,
            mode: "replace",
            units: "ui");
        Assert.Equal(geoBeforeReplace, settings.Geometry);

        // Mode replace keeps the default colour noise reduction of a new RAW and an old photo's processing version.
        var oldPhoto = new Adjustments { Processing = ProcessingIdentity.V4, Denoise = DenoiseSettings.NewRawDefault(waveletAvailable: true) };
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["light.exposure"] = 0.25 }, oldPhoto, ref filmId, mode: "replace", units: "ui");
        Assert.Equal(DenoiseSettings.NewRawDefault(waveletAvailable: true), oldPhoto.Denoise);
        Assert.Equal(ProcessingIdentity.V4, oldPhoto.Processing);
        var picture = new Adjustments { ExposureMode = 2 };
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["light.exposure"] = 0.25 }, picture, ref filmId, mode: "replace", units: "ui", isRaster: true);
        Assert.Equal(2, picture.ExposureMode);

        // Protocol units round-trip.
        AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?>
            {
                ["geometry.crop.x"] = 0.10,
                ["geometry.crop.width"] = 0.85,
                ["geometry.perspective.vertical"] = -0.30
            },
            settings,
            ref filmId,
            mode: "absolute",
            units: "protocol");
        Assert.Equal(0.10, settings.Geometry.CropX, 4);
        Assert.Equal(0.85, settings.Geometry.CropWidth, 4);
        Assert.Equal(-0.30, settings.Geometry.PerspectiveVertical, 4);
        _ = settings.Geometry.NativeConfig();

        var prompt = DarkroomSkillGuide.BuildSystemPrompt(DarkroomSkillProfile.Auto, "level horizon and crop clutter");
        Assert.Contains("geometry.straighten_degrees", prompt);
        Assert.Contains("POSITIVE +deg rotates CLOCKWISE", prompt);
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
        public int NotifyCount { get; set; }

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

    private sealed class FilmCatalogReplayEnvironment : IDarkroomEnvironmentAdapter
    {
        private readonly IReadOnlyList<FilmEntry> films;
        private readonly AgentScopesMetrics scopes = new(
            100, 100, 0.45, 0.1, 0.45, 0.9, 0.8, 0, 0, 0, 0, 20, 40, 1, 1, "balanced",
            [10, 20, 40, 20, 10], new AgentSkinAnchorMetrics(false, 0, 0, true), [], 5, 20, 50, 20, 5);
        public List<string?> RenderedFilmIds { get; } = [];
        public List<string?> RenderedRecipes { get; } = [];

        private readonly Adjustments start;

        public FilmCatalogReplayEnvironment(IReadOnlyList<FilmEntry> films, Adjustments? start = null) => (this.films, this.start) = (films, start ?? new());
        public Adjustments CaptureCurrentSettings() => start.Capture().Restore();
        public string? CaptureCurrentFilmId() => null;
        IReadOnlyList<FilmEntry>? IDarkroomEnvironmentAdapter.CaptureAvailableFilms() => films;

        public Task<(byte[] JpegBytes, AgentScopesMetrics Scopes)> RenderAndDiagnoseAsync(
            Adjustments candidateSettings,
            string? candidateFilmId,
            IReadOnlyList<AgentRegionAnchor> anchors,
            CancellationToken cancellationToken)
        {
            RenderedFilmIds.Add(candidateFilmId);
            RenderedRecipes.Add(candidateSettings.MasterRecipeID);
            return Task.FromResult((new byte[] { 0xFF, 0xD8, 0xFF, 0xD9 }, scopes));
        }

        public Task<bool> CommitSettingsAsync(
            Adjustments targetSettings,
            string? targetFilmId,
            IReadOnlyDictionary<string, object?> netDiffChanges,
            string summaryLabel,
            CancellationToken cancellationToken) => Task.FromResult(true);
    }

    [Fact]
    [Trait("Category", "Model")]
    public async Task DarkroomAgentOrchestrator_ResolvesCatalogFilmPathsAndMasterRecipesAndIgnoresUnknownLooksDuringLoop()
    {
        var dir = CreateTempDir("rawlab-agent-film-catalog");
        try
        {
            var cubePath = Path.Combine(dir, "classic-film.cube");
            File.WriteAllText(cubePath, "TITLE \"Classic\"\n");
            var env = new FilmCatalogReplayEnvironment([new FilmEntry("Classic Film", cubePath, null)]);
            var vlm = new MockScriptedVlmClient([
                new AgentVlmPlannerResponse(
                    "Apply catalog film by name",
                    new Dictionary<string, object?> { ["looks.reference"] = "Classic Film" },
                    Mode: "diff",
                    Done: false),
                new AgentVlmPlannerResponse(
                    "Attempt unknown look name",
                    new Dictionary<string, object?> { ["looks.reference"] = "nonexistent_hallucinated_look" },
                    Mode: "diff",
                    Done: true)
            ]);
            var orchestrator = new DarkroomAgentOrchestrator(vlm, env);
            var cfg = new AgentVlmProviderConfig
            {
                ProviderKind = AgentVlmProviderKind.OfflineLocal,
                EndpointUrl = "http://127.0.0.1:11434/v1/chat/completions",
                ModelName = "catalog-mock",
                OfflineOnly = true
            };

            var result = await orchestrator.RunAsync("Film look", cfg, apiKey: null, zeroWritePreview: true);
            Assert.True(result.Succeeded);
            Assert.Equal(3, env.RenderedFilmIds.Count);
            Assert.Null(env.RenderedFilmIds[0]);
            Assert.Equal(cubePath, env.RenderedFilmIds[1]);
            Assert.Equal(cubePath, env.RenderedFilmIds[2]);
            Assert.Equal(cubePath, result.FinalFilmId);
            Assert.Contains("looks.reference", result.Steps[0].AppliedChanges.Keys);
            Assert.DoesNotContain("looks.reference", result.Steps[1].AppliedChanges.Keys);
            Assert.Contains("looks.reference", result.Steps[1].ClampedOrScrubbedFields);
            Assert.Equal(["looks.reference"], result.AllClampedOrScrubbedFields);
        }
        finally
        {
            try { Directory.Delete(dir, true); } catch { }
        }
    }

    [Theory]
    [Trait("Category", "Model")]
    [InlineData("""{"kind":"builtin","id":"Teal_Test.cube"}""")]
    [InlineData("""{"id":"Teal"}""")]
    [InlineData("\"Teal\"")]
    public void LooksNamedLikeTheCatalogAreFoundInARealReply(string look)
    {
        var reply = HttpAgentVlmClient.ParsePlannerJson("{\"reasoning\":\"r\",\"mode\":\"diff\",\"done\":true,\"changes\":{\"looks.reference\":" + look + "}}");
        string? film = null;
        AgentV25ParameterMapper.ApplyChanges(reply.Changes, new Adjustments(), ref film,
            films: [new FilmEntry("None", null, null), new FilmEntry("Teal", @"C:\x\LUTs\Teal_Test.cube", null)]);
        Assert.Equal(@"C:\x\LUTs\Teal_Test.cube", film);
    }

    [Fact]
    [Trait("Category", "Model")]
    public async Task RecipeProposalShowsWhatTheAssistantChecked()
    {
        foreach (var recipe in MasterRecipe.All)
        foreach (var before in MasterRecipe.All.Except([recipe]).Prepend<MasterRecipe?>(null))
        {
            var start = new Adjustments();
            if (before != null) start.ApplyMasterRecipe(before); // 照片上已有别的配方
            var env = new FilmCatalogReplayEnvironment([], start);
            var vlm = new MockScriptedVlmClient([
                new AgentVlmPlannerResponse("Recipe", new Dictionary<string, object?> { ["looks.reference"] = recipe.Id }, Mode: "diff", Done: false),
                new AgentVlmPlannerResponse("Brighter", new Dictionary<string, object?> { ["light.exposure"] = 0.3 }, Mode: "diff", Done: true)
            ]);
            var cfg = new AgentVlmProviderConfig { ProviderKind = AgentVlmProviderKind.OfflineLocal, EndpointUrl = "http://127.0.0.1:11434/v1/chat/completions", ModelName = "m", OfflineOnly = true };
            var result = await new DarkroomAgentOrchestrator(vlm, env).RunAsync("Recipe", cfg, apiKey: null, zeroWritePreview: true);
            var shown = DarkroomAgentOrchestrator.ResolveProposal(result, start, null, []);
            var (want, got) = (AgentV25ParameterMapper.SnapshotUIState(result.FinalSettings, null), AgentV25ParameterMapper.SnapshotUIState(shown.PreviewSettings, shown.PreviewFilmId));
            string Text(object? value) => System.Text.Json.JsonSerializer.Serialize(value);
            Assert.Empty(want.Where(kv => Text(kv.Value) != Text(got[kv.Key])).Select(kv => $"{before?.Id} -> {recipe.Id} {kv.Key}: {Text(kv.Value)} -> {Text(got[kv.Key])}"));
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void RecipeSentBackKeepsTheUsersExposure()
    {
        var settings = new Adjustments();
        settings.ApplyMasterRecipe(MasterRecipe.All[0]);
        settings.Set(Parameter.Exposure, 1.1);
        string? film = null;
        var state = AgentV25ParameterMapper.SnapshotUIState(settings, film).Where(kv => kv.Key is "light.exposure" or "looks.reference").ToDictionary(kv => kv.Key, kv => kv.Value);
        AgentV25ParameterMapper.ApplyChanges(state, settings, ref film, films: [], mode: "absolute");
        Assert.Equal(1.1, settings[Parameter.Exposure], 6);
        Assert.Equal(MasterRecipe.All[0].Id, settings.MasterRecipeID);
    }

    [Theory]
    [Trait("Category", "Model")]
    [InlineData("diff")]
    [InlineData("absolute")]
    [InlineData("replace")]
    public void SliderSentWithARecipeCountsInAnyOrder(string mode)
    {
        var recipe = MasterRecipe.All[0];
        foreach (var keys in new string[][] { ["light.exposure", "looks.reference"], ["looks.reference", "light.exposure"] })
        {
            var settings = new Adjustments();
            string? film = null;
            AgentV25ParameterMapper.ApplyChanges(keys.ToDictionary(k => k, k => k == "light.exposure" ? (object?)0.5 : recipe.Id), settings, ref film, films: [], mode: mode);
            Assert.Equal(0.5, settings[Parameter.Exposure], 6);
            Assert.Equal(recipe.Id, settings.MasterRecipeID);
            Assert.Equal(RecipeOverlay.FromRecipe(recipe), settings.RecipeOverlay);
        }
    }

    [Theory]
    [Trait("Category", "Model")]
    [InlineData("diff")]
    [InlineData("absolute")]
    [InlineData("replace")]
    public void LookWhoseFileIsMissingIsKeptWhenSentBack(string mode)
    {
        const string look = @"Z:\gone\my look.cube";
        var settings = new Adjustments();
        string? film = look;
        var leftOut = new List<string>();
        var sentBack = System.Text.Json.JsonSerializer.SerializeToElement(AgentV25ParameterMapper.SnapshotUIState(settings, film)["looks.reference"]);
        AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["looks.reference"] = sentBack }, settings, ref film, films: [], mode: mode, leftOut: leftOut);
        Assert.Equal(look, film);
        Assert.Empty(leftOut);
    }

    [Theory]
    [Trait("Category", "Model")]
    [InlineData("""{"kind":"builtin","name":"Velvia"}""", false)]
    [InlineData("""{"kind":"builtin","id":5}""", false)]
    [InlineData("5", false)]
    [InlineData("null", true)]
    [InlineData("\"\"", true)]
    [InlineData("""{"kind":"neutral"}""", true)]
    [InlineData("""{"kind":"neutral","id":null}""", true)]
    [InlineData("""{"id":null}""", true)]
    public void OnlyAClearRequestRemovesTheLook(string look, bool cleared)
    {
        const string held = @"C:\x\LUTs\Teal_Test.cube";
        string[] looks = ["looks.reference"];
        string? film = held;
        var leftOut = new List<string>();
        var changes = new Dictionary<string, object?> { ["looks.reference"] = System.Text.Json.JsonDocument.Parse(look).RootElement };
        var applied = AgentV25ParameterMapper.ApplyChanges(changes, new Adjustments(), ref film, films: [], leftOut: leftOut);
        Assert.Equal(cleared ? null : held, film);
        Assert.Equal(cleared ? looks : [], applied);
        Assert.Equal(cleared ? [] : looks, leftOut);
    }

    [Theory]
    [Trait("Category", "Model")]
    [InlineData("true", false)]
    [InlineData("""["Teal"]""", false)]
    [InlineData("\"Teal\"", true)]
    [InlineData("""{"kind":"recipe","id":"hamada_daylight_v2"}""", true)]
    [InlineData("null", true)]
    public void LookThatCannotBeUsedHereIsLeftOut(string look, bool hdr)
    {
        const string held = @"C:\x\LUTs\Other.cube";
        var settings = new Adjustments();
        if (hdr) settings.HDR = new HDRSettings { Mode = HDRMode.Hdr };
        string? film = held;
        IReadOnlyList<string> Left(string value)
        {
            var leftOut = new List<string>();
            var changes = new Dictionary<string, object?> { ["looks.reference"] = System.Text.Json.JsonDocument.Parse(value).RootElement };
            Assert.Empty(AgentV25ParameterMapper.ApplyChanges(changes, settings, ref film, films: [new FilmEntry("Teal", @"C:\x\LUTs\Teal.cube", null)], leftOut: leftOut));
            Assert.Equal(held, film);
            return leftOut;
        }
        Assert.Equal(["looks.reference"], Left(look));
        // 原样传回读到的外观，不算没应用。
        if (hdr) Assert.Empty(Left(System.Text.Json.JsonSerializer.Serialize(AgentV25ParameterMapper.SnapshotUIState(settings, film)["looks.reference"])));
    }

    [Theory]
    [Trait("Category", "Model")]
    [InlineData("diff")]
    [InlineData("absolute")]
    [InlineData("replace")]
    public void RasterWhiteBalanceAssistantModesMasterRecipeAndRenderer(string mode)
    {
        var s = new Adjustments();
        string? film = null;
        var leftOut = new List<string>();
        var raw = new Dictionary<string, object?> { ["color.white_balance.temperature_kelvin"] = 4000.0, ["color.white_balance.tint"] = 18.0 };
        var sanitized = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(raw, mode: mode, currentUiState: AgentV25ParameterMapper.SnapshotUIState(s, film, isRaw: false), isHdrEditing: false).SanitizedChanges;
        var applied = AgentV25ParameterMapper.ApplyChanges(sanitized, s, ref film, mode: mode, units: "ui", leftOut: leftOut, isRaster: true);
        Assert.Contains("color.white_balance.temperature_kelvin", applied);
        Assert.Contains("color.white_balance.tint", applied);
        Assert.Empty(leftOut);
        Assert.True(s.CameraWhiteBalance);
        var rendered = PhotoInput.PrepareInputSettings("photo.jpg", s);
        Assert.Equal(4000.0, rendered[Parameter.Temperature], 2);
        Assert.Equal(18.0, rendered[Parameter.Tint], 2);

        // 只改 tint 不应覆盖已有色温；只改 mode=temperature/relative 不改数字；mode=camera/none 重置为 6500/0。
        if (mode == "diff")
        {
            var tintOnly = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(
                new Dictionary<string, object?> { ["color.white_balance.tint"] = 5.0 }, mode: "diff",
                currentUiState: AgentV25ParameterMapper.SnapshotUIState(s, film, isRaw: false), isHdrEditing: false).SanitizedChanges;
            AgentV25ParameterMapper.ApplyChanges(tintOnly, s, ref film, mode: "diff", units: "ui", isRaster: true);
            Assert.True(s.CameraWhiteBalance);
            Assert.Equal(4000.0, s[Parameter.Temperature], 2);
            Assert.Equal(23.0, s[Parameter.Tint], 2);

            foreach (var keepMode in new[] { "temperature", "relative" })
            {
                AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["color.white_balance.mode"] = keepMode }, s, ref film, mode: "diff", units: "ui", isRaster: true);
                Assert.True(s.CameraWhiteBalance);
                Assert.Equal(4000.0, s[Parameter.Temperature], 2);
                Assert.Equal(23.0, s[Parameter.Tint], 2);
            }
            foreach (var resetMode in new[] { "camera", "none" })
            {
                s.SetRelativeWhiteBalance(4200.0, 12.0);
                AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["color.white_balance.mode"] = resetMode }, s, ref film, mode: "diff", units: "ui", isRaster: true);
                Assert.True(s.CameraWhiteBalance);
                Assert.Equal(6500.0, s[Parameter.Temperature], 2);
                Assert.Equal(0.0, s[Parameter.Tint], 2);
            }
        }

        // 旧版大师配方（无 RecipeOverlay）仍锁定普通照片白平衡：进 leftOut，不进 applied，不改动白平衡。
        var legacyLocked = Adjustments.FromSnapshot(new Adjustments().Capture() with { MasterRecipeID = MasterRecipe.All[0].Id, MasterRecipeSettingsVersion = 5 });
        legacyLocked.SetRelativeWhiteBalance(6500.0, 0.0);
        var lockedLeftOut = new List<string>();
        var lockedApplied = AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["color.white_balance.temperature_kelvin"] = 4000.0, ["color.white_balance.tint"] = 18.0, ["color.white_balance.mode"] = "camera", ["light.exposure"] = 0.2 },
            legacyLocked, ref film, mode: "diff", units: "ui", leftOut: lockedLeftOut, isRaster: true);
        Assert.DoesNotContain("color.white_balance.temperature_kelvin", lockedApplied);
        Assert.DoesNotContain("color.white_balance.tint", lockedApplied);
        Assert.DoesNotContain("color.white_balance.mode", lockedApplied);
        Assert.Contains("color.white_balance.temperature_kelvin", lockedLeftOut);
        Assert.Contains("color.white_balance.tint", lockedLeftOut);
        Assert.Contains("color.white_balance.mode", lockedLeftOut);
        Assert.Contains("light.exposure", lockedApplied);
        Assert.Equal(6500.0, legacyLocked[Parameter.Temperature], 2);
        Assert.Equal(0.0, legacyLocked[Parameter.Tint], 2);

        // v6 大师配方不再锁定普通照片白平衡：色温、色调正常生效并保留 RecipeOverlay。
        var unlockedV6 = new Adjustments();
        unlockedV6.ApplyMasterRecipe(MasterRecipe.All[0], isRaw: false);
        var v6LeftOut = new List<string>();
        var v6Applied = AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["color.white_balance.temperature_kelvin"] = 4800.0, ["color.white_balance.tint"] = 14.0, ["light.exposure"] = 0.2 },
            unlockedV6, ref film, mode: "absolute", units: "ui", leftOut: v6LeftOut, isRaster: true);
        Assert.Contains("color.white_balance.temperature_kelvin", v6Applied);
        Assert.Contains("color.white_balance.tint", v6Applied);
        Assert.Empty(v6LeftOut);
        Assert.Equal(4800.0, unlockedV6[Parameter.Temperature], 2);
        Assert.Equal(14.0, unlockedV6[Parameter.Tint], 2);
        Assert.True(unlockedV6.IsOverlayRecipeActive);

        // RAW 与 HDR 保持原行为。
        var rawPhoto = new Adjustments();
        AgentV25ParameterMapper.ApplyChanges(new Dictionary<string, object?> { ["color.white_balance.temperature_kelvin"] = 4800.0 }, rawPhoto, ref film, mode: "absolute", units: "ui", isRaster: false);
        Assert.False(rawPhoto.CameraWhiteBalance);
        Assert.Equal(4800.0, rawPhoto[Parameter.Temperature], 2);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void JsonParsedWhiteBalanceModeOrderAndExposureMode()
    {
        static Dictionary<string, object?> ParseJson(string json)
        {
            using var doc = System.Text.Json.JsonDocument.Parse(json);
            return doc.RootElement.EnumerateObject().ToDictionary(p => p.Name, p => (object?)p.Value.Clone(), StringComparer.Ordinal);
        }
        string? film = null;
        foreach (var resetMode in new[] { "camera", "none" })
        {
            var s = new Adjustments();
            s.SetRelativeWhiteBalance(4200.0, 14.0);
            var leftOut = new List<string>();
            var applied = AgentV25ParameterMapper.ApplyChanges(ParseJson($"{{\"color.white_balance.mode\":\"{resetMode}\"}}"), s, ref film, mode: "diff", units: "ui", leftOut: leftOut, isRaster: true);
            Assert.Contains("color.white_balance.mode", applied);
            Assert.Empty(leftOut);
            Assert.True(s.CameraWhiteBalance);
            Assert.Equal(6500.0, s[Parameter.Temperature], 2);
            Assert.Equal(0.0, s[Parameter.Tint], 2);
        }
        foreach (var keepMode in new[] { "temperature", "relative" })
        {
            var s = new Adjustments();
            s.SetRelativeWhiteBalance(4200.0, 14.0);
            var leftOut = new List<string>();
            var applied = AgentV25ParameterMapper.ApplyChanges(ParseJson($"{{\"color.white_balance.mode\":\"{keepMode}\"}}"), s, ref film, mode: "diff", units: "ui", leftOut: leftOut, isRaster: true);
            Assert.Contains("color.white_balance.mode", applied);
            Assert.Empty(leftOut);
            Assert.True(s.CameraWhiteBalance);
            Assert.Equal(4200.0, s[Parameter.Temperature], 2);
            Assert.Equal(14.0, s[Parameter.Tint], 2);
        }
        foreach (var editMode in new[] { "diff", "absolute" })
        foreach (var startK in new[] { 6500.0, 4000.0 })
        foreach (var json in new[] {
            "{\"color.white_balance.mode\":\"camera\",\"color.white_balance.temperature_kelvin\":5000}",
            "{\"color.white_balance.temperature_kelvin\":5000,\"color.white_balance.mode\":\"camera\"}"
        })
        {
            var s = new Adjustments();
            s.SetRelativeWhiteBalance(startK, 10.0);
            AgentV25ParameterMapper.ApplyChanges(ParseJson(json), s, ref film, mode: editMode, units: "ui", isRaster: true);
            Assert.True(s.CameraWhiteBalance);
            Assert.Equal(5000.0, s[Parameter.Temperature], 2);
            Assert.Equal(0.0, s[Parameter.Tint], 2);
        }

        // RAW: JSON mode=temperature 与 mode=camera 及顺序，未知模式进 leftOut；light.exposure_mode 已知生效，未知不静默改 preview_display。
        var raw = new Adjustments { ExposureMode = 0 };
        raw.ResolveWhiteBalance((5300.0, 8.0));
        var rawLeft = new List<string>();
        var rawTempApp = AgentV25ParameterMapper.ApplyChanges(ParseJson("{\"color.white_balance.mode\":\"temperature\"}"), raw, ref film, mode: "diff", units: "ui", leftOut: rawLeft, isRaster: false);
        Assert.Contains("color.white_balance.mode", rawTempApp);
        Assert.Empty(rawLeft);
        Assert.False(raw.CameraWhiteBalance);
        Assert.Equal(5300.0, raw[Parameter.Temperature], 2);
        Assert.Equal(8.0, raw[Parameter.Tint], 2);

        raw.Set(Parameter.Temperature, 4100.0);
        var rawCamApp = AgentV25ParameterMapper.ApplyChanges(ParseJson("{\"color.white_balance.mode\":\"camera\"}"), raw, ref film, mode: "diff", units: "ui", leftOut: rawLeft, isRaster: false);
        Assert.Contains("color.white_balance.mode", rawCamApp);
        Assert.True(raw.CameraWhiteBalance);
        Assert.Equal(5300.0, raw[Parameter.Temperature], 2);

        var expOk = AgentV25ParameterMapper.ApplyChanges(ParseJson("{\"light.exposure_mode\":\"sensor\"}"), raw, ref film, mode: "diff", units: "ui", leftOut: rawLeft, isRaster: false);
        Assert.Contains("light.exposure_mode", expOk);
        Assert.Equal(2, raw.ExposureMode);
        var expBad = AgentV25ParameterMapper.ApplyChanges(ParseJson("{\"light.exposure_mode\":\"bogus\"}"), raw, ref film, mode: "diff", units: "ui", leftOut: rawLeft, isRaster: false);
        Assert.DoesNotContain("light.exposure_mode", expBad);
        Assert.Contains("light.exposure_mode", rawLeft);
        Assert.Equal(2, raw.ExposureMode);
    }

    private sealed class FakeRpcHandler : IAgentWindowRpcHandler
    {
        private readonly AgentSessionController controller;
        private readonly Adjustments settings = new();
        private string? filmId;
        public string? CurrentPhotoPath => "C:\\Fixtures\\Sample.dng";

        public FakeRpcHandler(AgentSessionController controller) => this.controller = controller;

        public Dictionary<string, object?> HandleCapabilities()
        {
            controller.EnsureExternalTakeoverEnabled();
            return new()
            {
                ["version"] = 1,
                ["window_id"] = controller.WindowId,
                ["takeover_enabled"] = true
            };
        }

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
