using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace RawLab.Windows.Agent;

public enum AgentVlmFailureKind
{
    OfflineModeBlocksCloud,
    OfflineProviderRequiresLoopback,
    MissingApiKey,
    InvalidEndpointUrl,
    CloudConsentRequired,
    NetworkFailure,
    InvalidResponse
}

public sealed class AgentVlmClientException : Exception
{
    public AgentVlmFailureKind Kind { get; }

    public AgentVlmClientException(AgentVlmFailureKind kind, string message, Exception? inner = null)
        : base(message, inner)
    {
        Kind = kind;
    }
}

public sealed record AgentVlmPlanRequest(
    string UserGoal,
    int StepIndex,
    int MaxSteps,
    bool IsConvergencePass,
    byte[] PreviewJpegBytes,
    AgentScopesMetrics Scopes,
    IReadOnlyDictionary<string, object?> CurrentUiParams,
    IReadOnlyDictionary<string, object?> NetDiffSinceStart,
    bool IsHdrEditing,
    AgentVlmProviderConfig ProviderConfig,
    string? ApiKey,
    IReadOnlyList<AgentRegionAnchor>? Anchors = null,
    string? SkillProfile = null,
    string? CustomSkillMarkdown = null);

public sealed record AgentVlmPlannerResponse(
    string Reasoning,
    IReadOnlyDictionary<string, object?> Changes,
    string Mode = "diff",
    bool Done = true,
    string? Confidence = null);

public interface IAgentVlmClient
{
    Task<AgentVlmPlannerResponse> PlanNextStepAsync(AgentVlmPlanRequest request, CancellationToken cancellationToken = default);
}

public sealed class HttpAgentVlmClient : IAgentVlmClient
{
    private readonly HttpClient httpClient;

    public HttpAgentVlmClient(HttpClient? httpClient = null)
    {
        this.httpClient = httpClient ?? new HttpClient { Timeout = TimeSpan.FromSeconds(45) };
    }

    /// <summary>
    /// Validates offline policy, loopback host for offline_local, endpoint URL, and BYOK API key
    /// BEFORE triggering any cloud upload consent modal or network request.
    /// </summary>
    public static void ValidatePreconditions(AgentVlmProviderConfig config, string? apiKey)
    {
        ArgumentNullException.ThrowIfNull(config);
        if (!Uri.TryCreate(config.EndpointUrl, UriKind.Absolute, out var uri) ||
            (uri.Scheme != Uri.UriSchemeHttp && uri.Scheme != Uri.UriSchemeHttps))
        {
            throw new AgentVlmClientException(AgentVlmFailureKind.InvalidEndpointUrl,
                "Assistant VLM endpoint URL must be an absolute HTTP/HTTPS URL.");
        }

        if (config.OfflineOnly && config.ProviderKind.IsCloud())
        {
            throw new AgentVlmClientException(AgentVlmFailureKind.OfflineModeBlocksCloud,
                "Offline-only mode is enabled; cloud VLM providers are blocked.");
        }

        if (config.ProviderKind == AgentVlmProviderKind.OfflineLocal && !IsLoopbackHost(uri.Host))
        {
            throw new AgentVlmClientException(AgentVlmFailureKind.OfflineProviderRequiresLoopback,
                $"Local offline provider endpoint must target localhost/127.0.0.1/::1 (got '{uri.Host}').");
        }

        if (config.ProviderKind.IsCloud() && string.IsNullOrWhiteSpace(apiKey))
        {
            throw new AgentVlmClientException(AgentVlmFailureKind.MissingApiKey,
                "An API key is required for the selected cloud VLM provider.");
        }
    }

    public static bool IsLoopbackHost(string host)
    {
        if (string.IsNullOrWhiteSpace(host)) return false;
        var clean = host.Trim('[', ']');
        if (string.Equals(clean, "localhost", StringComparison.OrdinalIgnoreCase))
            return true;
        return IPAddress.TryParse(clean, out var addr) && IPAddress.IsLoopback(addr);
    }

    private static readonly Regex ThinkBlockRegex = new(
        @"<think\b[^>]*>.*?</think>",
        RegexOptions.IgnoreCase | RegexOptions.Singleline | RegexOptions.Compiled);

    public static string NormalizeOpenAiChatUrl(string endpointUrl)
    {
        var trimmed = (endpointUrl ?? string.Empty).Trim();
        if (!Uri.TryCreate(trimmed, UriKind.Absolute, out var uri))
            return trimmed;

        var path = uri.AbsolutePath.TrimEnd('/');
        if (string.IsNullOrEmpty(path))
            path = "/v1/chat/completions";
        else if (!path.EndsWith("/chat/completions", StringComparison.OrdinalIgnoreCase))
            path += "/chat/completions";

        var builder = new UriBuilder(uri) { Path = path };
        return builder.Uri.ToString();
    }

    public static bool IsReasoningOpenAiModel(string? modelName)
    {
        var lower = (modelName ?? string.Empty).Trim().ToLowerInvariant();
        return lower.Contains("deepseek-reasoner", StringComparison.Ordinal) ||
               lower.Contains("deepseek-r1", StringComparison.Ordinal);
    }

    public static bool IsTextOnlyImageRejection(HttpStatusCode statusCode, string rawBody)
    {
        if (statusCode != HttpStatusCode.BadRequest && (int)statusCode != 422)
            return false;
        var lower = (rawBody ?? string.Empty).ToLowerInvariant();
        return lower.Contains("image_url", StringComparison.Ordinal) ||
               lower.Contains("multimodal", StringComparison.Ordinal) ||
               lower.Contains("vision", StringComparison.Ordinal) ||
               lower.Contains("expected a string", StringComparison.Ordinal) ||
               lower.Contains("image input", StringComparison.Ordinal);
    }

    public static string StripThinkingBlocks(string raw) =>
        string.IsNullOrEmpty(raw) ? string.Empty : ThinkBlockRegex.Replace(raw, string.Empty).Trim();

    public async Task<AgentVlmPlannerResponse> PlanNextStepAsync(
        AgentVlmPlanRequest request,
        CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(request);
        ValidatePreconditions(request.ProviderConfig, request.ApiKey);

        if (request.ProviderConfig.ProviderKind.IsCloud() && !request.ProviderConfig.CloudUploadConsentGranted)
        {
            throw new AgentVlmClientException(AgentVlmFailureKind.CloudConsentRequired,
                "Cloud preview upload consent has not been granted.");
        }

        var promptText = BuildPromptText(request);
        var systemInstruction = DarkroomSkillGuide.BuildSystemPrompt(
            request.SkillProfile, request.UserGoal, request.Anchors, request.CustomSkillMarkdown, request.IsConvergencePass);
        var hasImage = request.PreviewJpegBytes.Length > 0;
        var b64Jpeg = hasImage ? Convert.ToBase64String(request.PreviewJpegBytes) : "";
        var isOpenAiLike = request.ProviderConfig.ProviderKind is AgentVlmProviderKind.OpenAICompatible or AgentVlmProviderKind.OfflineLocal;
        var forceTextOnly = false;

        try
        {
            string rawBody;
            while (true)
            {
                using var message = BuildHttpRequest(request.ProviderConfig, request.ApiKey, systemInstruction, promptText, b64Jpeg, forceTextOnly);
                using var response = await httpClient.SendAsync(message, cancellationToken).ConfigureAwait(false);
                rawBody = await response.Content.ReadAsStringAsync(cancellationToken).ConfigureAwait(false);
                if (response.IsSuccessStatusCode)
                    break;
                if (isOpenAiLike && hasImage && !forceTextOnly && IsTextOnlyImageRejection(response.StatusCode, rawBody))
                {
                    forceTextOnly = true;
                    continue;
                }
                var redacted = AgentSecretRedactor.Redact(rawBody, request.ApiKey);
                throw new AgentVlmClientException(AgentVlmFailureKind.NetworkFailure,
                    $"VLM HTTP {(int)response.StatusCode}: {Truncate(redacted, 280)}");
            }
            var (assistantText, reasoningContent) = ExtractAssistantPayload(request.ProviderConfig.ProviderKind, rawBody);
            var parsed = ParsePlannerJson(assistantText);
            if (string.IsNullOrWhiteSpace(parsed.Reasoning) && !string.IsNullOrWhiteSpace(reasoningContent))
            {
                var trimmedReasoning = reasoningContent.Trim();
                parsed = parsed with { Reasoning = trimmedReasoning.Length <= 240 ? trimmedReasoning : trimmedReasoning[..240] };
            }
            return parsed;
        }
        catch (AgentVlmClientException)
        {
            throw;
        }
        catch (OperationCanceledException)
        {
            throw;
        }
        catch (Exception error)
        {
            var redacted = AgentSecretRedactor.Redact(error.Message, request.ApiKey);
            throw new AgentVlmClientException(AgentVlmFailureKind.NetworkFailure, redacted, error);
        }
    }

    private static HttpRequestMessage BuildHttpRequest(
        AgentVlmProviderConfig config,
        string? apiKey,
        string systemInstruction,
        string promptText,
        string b64Jpeg,
        bool forceTextOnly = false)
    {

        HttpRequestMessage req;
        switch (config.ProviderKind)
        {
            case AgentVlmProviderKind.Anthropic:
            {
                req = new HttpRequestMessage(HttpMethod.Post, config.EndpointUrl);
                if (!string.IsNullOrWhiteSpace(apiKey))
                    req.Headers.Add("x-api-key", apiKey);
                req.Headers.Add("anthropic-version", "2023-06-01");
                var body = new
                {
                    model = config.ModelName,
                    max_tokens = 900,
                    system = systemInstruction,
                    messages = new[]
                    {
                        new
                        {
                            role = "user",
                            content = new object[]
                            {
                                new { type = "image", source = new { type = "base64", media_type = "image/jpeg", data = b64Jpeg } },
                                new { type = "text", text = promptText }
                            }
                        }
                    }
                };
                req.Content = new StringContent(JsonSerializer.Serialize(body), Encoding.UTF8, "application/json");
                return req;
            }
            case AgentVlmProviderKind.Gemini:
            {
                req = new HttpRequestMessage(HttpMethod.Post, config.EndpointUrl);
                if (!string.IsNullOrWhiteSpace(apiKey))
                    req.Headers.Add("x-goog-api-key", apiKey);
                var body = new
                {
                    contents = new[]
                    {
                        new
                        {
                            parts = new object[]
                            {
                                new { text = systemInstruction + "\n\n" + promptText },
                                new { inline_data = new { mime_type = "image/jpeg", data = b64Jpeg } }
                            }
                        }
                    },
                    generationConfig = new { temperature = 0.2 }
                };
                req.Content = new StringContent(JsonSerializer.Serialize(body), Encoding.UTF8, "application/json");
                return req;
            }
            default:
            {
                req = new HttpRequestMessage(HttpMethod.Post, NormalizeOpenAiChatUrl(config.EndpointUrl));
                if (!string.IsNullOrWhiteSpace(apiKey))
                    req.Headers.Authorization = new AuthenticationHeaderValue("Bearer", apiKey);
                object userContent = !forceTextOnly && !string.IsNullOrEmpty(b64Jpeg)
                    ? new object[]
                    {
                        new { type = "text", text = promptText },
                        new { type = "image_url", image_url = new { url = "data:image/jpeg;base64," + b64Jpeg } }
                    }
                    : promptText;
                var body = new Dictionary<string, object?>
                {
                    ["model"] = config.ModelName,
                    ["messages"] = new object[]
                    {
                        new { role = "system", content = systemInstruction },
                        new { role = "user", content = userContent }
                    }
                };
                if (!IsReasoningOpenAiModel(config.ModelName))
                    body["temperature"] = 0.2;
                req.Content = new StringContent(JsonSerializer.Serialize(body), Encoding.UTF8, "application/json");
                return req;
            }
        }
    }

    // 一块栅格蒙版有 30–250 KB 的 base64，对模型没有意义，还会超出提示长度。
    private static Dictionary<string, object?> WithoutRasterData(IReadOnlyDictionary<string, object?> ui) =>
        ui.ToDictionary(kv => kv.Key, kv => kv.Key == "local.masks" ? LocalMaskRasterParams.WithoutData(kv.Value) : kv.Value);

    private static string BuildPromptText(AgentVlmPlanRequest req)
    {
        var payload = new Dictionary<string, object?>
        {
            ["user_goal"] = req.UserGoal,
            ["step"] = req.StepIndex,
            ["max_steps"] = req.MaxSteps,
            ["is_convergence_pass"] = req.IsConvergencePass,
            ["rendition"] = req.IsHdrEditing ? "hdr" : "sdr",
            ["skill_profile"] = DarkroomSkillGuide.InferEffectiveProfile(req.SkillProfile, req.UserGoal, req.Anchors),
            ["scope_hints"] = DarkroomSkillGuide.ComputeScopeHints(req.Scopes),
            ["scopes"] = req.Scopes.ToDictionary(),
            ["current_ui_params"] = WithoutRasterData(req.CurrentUiParams),
            ["net_diff_since_start"] = WithoutRasterData(req.NetDiffSinceStart)
        };
        if (req.Anchors is { Count: > 0 })
            payload["region_anchors"] = req.Anchors.Select(a => new { id = a.Id, x = a.NormX, y = a.NormY, kind = a.Kind }).ToArray();
        return JsonSerializer.Serialize(payload);
    }

    private static (string Content, string? ReasoningContent) ExtractAssistantPayload(AgentVlmProviderKind kind, string rawBody)
    {
        using var doc = JsonDocument.Parse(rawBody);
        var root = doc.RootElement;
        switch (kind)
        {
            case AgentVlmProviderKind.Anthropic:
                if (root.TryGetProperty("content", out var content) && content.ValueKind == JsonValueKind.Array)
                {
                    foreach (var block in content.EnumerateArray())
                    {
                        if (block.TryGetProperty("text", out var txt) && txt.ValueKind == JsonValueKind.String)
                            return (txt.GetString() ?? "", null);
                    }
                }
                break;
            case AgentVlmProviderKind.Gemini:
                if (root.TryGetProperty("candidates", out var candidates) && candidates.ValueKind == JsonValueKind.Array &&
                    candidates.GetArrayLength() > 0 &&
                    candidates[0].TryGetProperty("content", out var c) &&
                    c.TryGetProperty("parts", out var parts) && parts.ValueKind == JsonValueKind.Array)
                {
                    foreach (var p in parts.EnumerateArray())
                    {
                        if (p.TryGetProperty("text", out var txt) && txt.ValueKind == JsonValueKind.String)
                            return (txt.GetString() ?? "", null);
                    }
                }
                break;
            default:
                if (root.TryGetProperty("choices", out var choices) && choices.ValueKind == JsonValueKind.Array &&
                    choices.GetArrayLength() > 0 &&
                    choices[0].TryGetProperty("message", out var msg))
                {
                    string? reasoning = msg.TryGetProperty("reasoning_content", out var rEl) && rEl.ValueKind == JsonValueKind.String
                        ? rEl.GetString()
                        : null;
                    if (msg.TryGetProperty("content", out var msgContent) && msgContent.ValueKind == JsonValueKind.String)
                        return (msgContent.GetString() ?? "", reasoning);
                }
                break;
        }
        return (rawBody, null);
    }

    public static AgentVlmPlannerResponse ParsePlannerJson(string assistantText)
    {
        var jsonSlice = ExtractJsonObject(assistantText);
        if (jsonSlice == null)
            throw new AgentVlmClientException(AgentVlmFailureKind.InvalidResponse, "Planner response did not contain valid JSON.");

        using var doc = JsonDocument.Parse(jsonSlice);
        var root = doc.RootElement;
        if (root.ValueKind != JsonValueKind.Object)
            throw new AgentVlmClientException(AgentVlmFailureKind.InvalidResponse, "Planner JSON root must be an object.");

        var reasoning = root.TryGetProperty("reasoning", out var rEl) && rEl.ValueKind == JsonValueKind.String
            ? rEl.GetString() ?? ""
            : "";
        var mode = root.TryGetProperty("mode", out var mEl) && mEl.ValueKind == JsonValueKind.String
            ? mEl.GetString() ?? "diff"
            : "diff";
        var done = !root.TryGetProperty("done", out var dEl) || dEl.ValueKind == JsonValueKind.True;
        var confidence = root.TryGetProperty("confidence", out var cEl) && cEl.ValueKind == JsonValueKind.String
            ? cEl.GetString()
            : null;

        var changes = new Dictionary<string, object?>(StringComparer.Ordinal);
        if (root.TryGetProperty("changes", out var chEl) && chEl.ValueKind == JsonValueKind.Object)
        {
            foreach (var prop in chEl.EnumerateObject())
            {
                changes[prop.Name] = prop.Value.Clone();
            }
        }
        return new AgentVlmPlannerResponse(reasoning, changes, mode, done, confidence);
    }

    private static string? ExtractJsonObject(string raw)
    {
        if (string.IsNullOrWhiteSpace(raw)) return null;
        var trimmed = StripThinkingBlocks(raw);
        var start = trimmed.IndexOf('{');
        var end = trimmed.LastIndexOf('}');
        if (start < 0 || end <= start) return null;
        return trimmed.Substring(start, end - start + 1);
    }

    private static string Truncate(string s, int max) => s.Length <= max ? s : s[..max] + "...";
}

public sealed class MockScriptedVlmClient : IAgentVlmClient
{
    private readonly Queue<AgentVlmPlannerResponse> script;
    private readonly Func<AgentVlmPlanRequest, AgentVlmPlannerResponse>? factory;
    public List<AgentVlmPlanRequest> RecordedRequests { get; } = [];

    public MockScriptedVlmClient(IEnumerable<AgentVlmPlannerResponse> responses)
    {
        script = new Queue<AgentVlmPlannerResponse>(responses);
    }

    public MockScriptedVlmClient(Func<AgentVlmPlanRequest, AgentVlmPlannerResponse> factory)
    {
        script = new Queue<AgentVlmPlannerResponse>();
        this.factory = factory;
    }

    public Task<AgentVlmPlannerResponse> PlanNextStepAsync(AgentVlmPlanRequest request, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        RecordedRequests.Add(request);
        if (factory != null)
            return Task.FromResult(factory(request));
        if (script.Count == 0)
            return Task.FromResult(new AgentVlmPlannerResponse("Done", new Dictionary<string, object?>(), "diff", true));
        return Task.FromResult(script.Dequeue());
    }
}
