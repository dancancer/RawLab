using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Text.RegularExpressions;

namespace RawLab.Windows.Agent;

public enum AgentVlmProviderKind
{
    OfflineLocal,
    OpenAICompatible,
    Anthropic,
    Gemini
}

public static class AgentVlmProviderKindExtensions
{
    public static bool IsCloud(this AgentVlmProviderKind kind) => kind != AgentVlmProviderKind.OfflineLocal;

    public static string ToWireString(this AgentVlmProviderKind kind) => kind switch
    {
        AgentVlmProviderKind.OfflineLocal => "offline_local",
        AgentVlmProviderKind.OpenAICompatible => "openai_compatible",
        AgentVlmProviderKind.Anthropic => "anthropic",
        AgentVlmProviderKind.Gemini => "gemini",
        _ => "offline_local"
    };

    public static AgentVlmProviderKind ParseOrDefault(string? value) => value switch
    {
        "openai_compatible" => AgentVlmProviderKind.OpenAICompatible,
        "anthropic" => AgentVlmProviderKind.Anthropic,
        "gemini" => AgentVlmProviderKind.Gemini,
        _ => AgentVlmProviderKind.OfflineLocal
    };
}

public interface IAgentSecretStore
{
    void SetSecret(string account, string value);
    string? GetSecret(string account);
    void DeleteSecret(string account);
}

public sealed class InMemoryAgentSecretStore : IAgentSecretStore
{
    private readonly Dictionary<string, string> secrets = new(StringComparer.Ordinal);
    private readonly object gate = new();

    public void SetSecret(string account, string value)
    {
        lock (gate) { secrets[account] = value; }
    }

    public string? GetSecret(string account)
    {
        lock (gate) { return secrets.TryGetValue(account, out var val) ? val : null; }
    }

    public void DeleteSecret(string account)
    {
        lock (gate) { secrets.Remove(account); }
    }
}

/// <summary>
/// Encrypts API keys at rest via Windows DPAPI (crypt32.dll CryptProtectData / CryptUnprotectData)
/// scoped to the current Windows user without adding external NuGet dependencies.
/// </summary>
public sealed class WindowsDpapiSecretStore : IAgentSecretStore
{
    private const uint CryptProtectUiForbidden = 0x1;
    private static readonly byte[] EntropyBytes = Encoding.UTF8.GetBytes("RawLab.DarkroomAgent.DPAPI.v1");

    private readonly string storageFilePath;
    private readonly object gate = new();

    public WindowsDpapiSecretStore(string storageDirectory)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(storageDirectory);
        storageFilePath = Path.Combine(storageDirectory, "agent-secrets.dpapi");
    }

    public void SetSecret(string account, string value)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(account);
        ArgumentNullException.ThrowIfNull(value);
        lock (gate)
        {
            var map = ReadMapLocked();
            map[account] = value;
            WriteMapLocked(map);
        }
    }

    public string? GetSecret(string account)
    {
        if (string.IsNullOrWhiteSpace(account)) return null;
        lock (gate)
        {
            var map = ReadMapLocked();
            return map.TryGetValue(account, out var val) ? val : null;
        }
    }

    public void DeleteSecret(string account)
    {
        if (string.IsNullOrWhiteSpace(account)) return;
        lock (gate)
        {
            var map = ReadMapLocked();
            if (map.Remove(account))
            {
                if (map.Count == 0 && File.Exists(storageFilePath))
                    File.Delete(storageFilePath);
                else
                    WriteMapLocked(map);
            }
        }
    }

    private Dictionary<string, string> ReadMapLocked()
    {
        if (!File.Exists(storageFilePath))
            return new Dictionary<string, string>(StringComparer.Ordinal);
        var protectedBytes = File.ReadAllBytes(storageFilePath);
        if (protectedBytes.Length == 0)
            return new Dictionary<string, string>(StringComparer.Ordinal);
        var plaintext = UnprotectBytes(protectedBytes);
        return JsonSerializer.Deserialize<Dictionary<string, string>>(plaintext) ??
               new Dictionary<string, string>(StringComparer.Ordinal);
    }

    private void WriteMapLocked(Dictionary<string, string> map)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(storageFilePath)!);
        var plaintext = JsonSerializer.SerializeToUtf8Bytes(map);
        var protectedBytes = ProtectBytes(plaintext);
        var tmp = storageFilePath + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            File.WriteAllBytes(tmp, protectedBytes);
            File.Move(tmp, storageFilePath, overwrite: true);
        }
        finally
        {
            if (File.Exists(tmp)) File.Delete(tmp);
        }
    }

    internal static byte[] ProtectBytes(byte[] plaintext)
    {
        if (!OperatingSystem.IsWindows())
            throw new PlatformNotSupportedException("Windows DPAPI is only available on Windows.");
        return DpapiNativeCall(plaintext, protect: true);
    }

    internal static byte[] UnprotectBytes(byte[] cipherBytes)
    {
        if (!OperatingSystem.IsWindows())
            throw new PlatformNotSupportedException("Windows DPAPI is only available on Windows.");
        return DpapiNativeCall(cipherBytes, protect: false);
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct DataBlob
    {
        public int cbData;
        public IntPtr pbData;
    }

    [DllImport("crypt32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool CryptProtectData(
        ref DataBlob pDataIn,
        string? szDataDescr,
        ref DataBlob pOptionalEntropy,
        IntPtr pvReserved,
        IntPtr pPromptStruct,
        uint dwFlags,
        out DataBlob pDataOut);

    [DllImport("crypt32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool CryptUnprotectData(
        ref DataBlob pDataIn,
        IntPtr ppszDataDescr,
        ref DataBlob pOptionalEntropy,
        IntPtr pvReserved,
        IntPtr pPromptStruct,
        uint dwFlags,
        out DataBlob pDataOut);

    [DllImport("kernel32.dll")]
    private static extern IntPtr LocalFree(IntPtr hMem);

    private static unsafe byte[] DpapiNativeCall(byte[] input, bool protect)
    {
        var inputHandle = GCHandle.Alloc(input, GCHandleType.Pinned);
        var entropyHandle = GCHandle.Alloc(EntropyBytes, GCHandleType.Pinned);
        var outBlob = default(DataBlob);
        try
        {
            var inBlob = new DataBlob { cbData = input.Length, pbData = inputHandle.AddrOfPinnedObject() };
            var entropyBlob = new DataBlob { cbData = EntropyBytes.Length, pbData = entropyHandle.AddrOfPinnedObject() };
            var ok = protect
                ? CryptProtectData(ref inBlob, "RawLab.Agent.Secret", ref entropyBlob, IntPtr.Zero, IntPtr.Zero, CryptProtectUiForbidden, out outBlob)
                : CryptUnprotectData(ref inBlob, IntPtr.Zero, ref entropyBlob, IntPtr.Zero, IntPtr.Zero, CryptProtectUiForbidden, out outBlob);
            if (!ok)
                throw new CryptographicException(Marshal.GetLastWin32Error());
            var result = new byte[outBlob.cbData];
            if (outBlob.cbData > 0)
                Marshal.Copy(outBlob.pbData, result, 0, outBlob.cbData);
            return result;
        }
        finally
        {
            if (outBlob.pbData != IntPtr.Zero) LocalFree(outBlob.pbData);
            if (inputHandle.IsAllocated) inputHandle.Free();
            if (entropyHandle.IsAllocated) entropyHandle.Free();
        }
    }
}

public static class AgentSecretRedactor
{
    private static readonly Regex[] Patterns =
    [
        new(@"(Bearer\s+)[A-Za-z0-9._\-]{8,}", RegexOptions.IgnoreCase | RegexOptions.Compiled),
        new(@"((?:x-api-key|x-goog-api-key|authorization|api_key)\s*[:=]\s*)[A-Za-z0-9._\-]{6,}", RegexOptions.IgnoreCase | RegexOptions.Compiled),
        new(@"\bsk-[A-Za-z0-9_\-]{12,}", RegexOptions.Compiled),
        new(@"\bsk-ant-[A-Za-z0-9_\-]{12,}", RegexOptions.Compiled),
        new(@"\bAIza[0-9A-Za-z\-_]{20,}", RegexOptions.Compiled)
    ];

    public static string Redact(string? text, string? explicitSecret = null)
    {
        if (string.IsNullOrEmpty(text)) return "";
        var output = text;
        if (!string.IsNullOrEmpty(explicitSecret) && explicitSecret.Length >= 4)
            output = output.Replace(explicitSecret, "[REDACTED]", StringComparison.Ordinal);
        foreach (var pattern in Patterns)
        {
            output = pattern.Replace(output, m => m.Groups.Count > 1 && m.Groups[1].Success
                ? m.Groups[1].Value + "[REDACTED]"
                : "[REDACTED]");
        }
        return output;
    }
}

public sealed record AgentVlmProviderConfig
{
    public AgentVlmProviderKind ProviderKind { get; init; } = AgentVlmProviderKind.OfflineLocal;
    public string EndpointUrl { get; init; } = "http://127.0.0.1:11434/v1/chat/completions";
    public string ModelName { get; init; } = "qwen2.5-vl-7b";
    public bool OfflineOnly { get; init; } = true;
    public bool CloudUploadConsentGranted { get; init; }
    public string ApiKeyAccount { get; init; } = "darkroom_vlm_api_key";

    public static AgentVlmProviderConfig Default { get; } = new();
}

public sealed class DarkroomAgentSettingsStore
{
    private sealed record PersistedDocument
    {
        [JsonPropertyName("ipc_takeover_enabled")]
        public bool IpcTakeoverEnabled { get; init; } = true;

        [JsonPropertyName("provider_kind")]
        public string ProviderKind { get; init; } = "offline_local";

        [JsonPropertyName("endpoint_url")]
        public string EndpointUrl { get; init; } = "http://127.0.0.1:11434/v1/chat/completions";

        [JsonPropertyName("model_name")]
        public string ModelName { get; init; } = "qwen2.5-vl-7b";

        [JsonPropertyName("offline_only")]
        public bool OfflineOnly { get; init; } = true;

        [JsonPropertyName("cloud_upload_consent_granted")]
        public bool CloudUploadConsentGranted { get; init; }

        [JsonPropertyName("auto_snapshot_before_agent_edit")]
        public bool AutoSnapshotBeforeAgentEdit { get; init; } = true;

        [JsonPropertyName("zero_write_preview_default")]
        public bool ZeroWritePreviewDefault { get; init; }

        [JsonPropertyName("api_key_account")]
        public string ApiKeyAccount { get; init; } = "darkroom_vlm_api_key";

        [JsonPropertyName("skill_profile")]
        public string SkillProfile { get; init; } = DarkroomSkillProfile.Auto;

        [JsonPropertyName("custom_skill_path")]
        public string CustomSkillPath { get; init; } = "";
    }

    private readonly string settingsFilePath;
    private readonly IAgentSecretStore secretStore;
    private readonly object gate = new();
    private PersistedDocument current;

    public DarkroomAgentSettingsStore(string agentDirectory, IAgentSecretStore? secretStore = null)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(agentDirectory);
        settingsFilePath = Path.Combine(agentDirectory, "agent-settings.json");
        this.secretStore = secretStore ?? new WindowsDpapiSecretStore(agentDirectory);
        current = LoadFromDisk();
    }

    public event Action? Changed;

    public bool IpcTakeoverEnabled
    {
        get { lock (gate) return current.IpcTakeoverEnabled; }
        set => Update(d => d with { IpcTakeoverEnabled = value });
    }

    public bool AutoSnapshotBeforeAgentEdit
    {
        get { lock (gate) return current.AutoSnapshotBeforeAgentEdit; }
        set => Update(d => d with { AutoSnapshotBeforeAgentEdit = value });
    }

    public bool ZeroWritePreviewDefault
    {
        get { lock (gate) return current.ZeroWritePreviewDefault; }
        set => Update(d => d with { ZeroWritePreviewDefault = value });
    }

    public string SkillProfile
    {
        get { lock (gate) return DarkroomSkillProfile.Normalize(current.SkillProfile); }
        set => Update(d => d with { SkillProfile = DarkroomSkillProfile.Normalize(value) });
    }

    public string CustomSkillPath
    {
        get { lock (gate) return current.CustomSkillPath ?? ""; }
        set => Update(d => d with { CustomSkillPath = (value ?? "").Trim() });
    }

    public string? LoadActiveCustomSkillMarkdown()
    {
        var path = CustomSkillPath;
        if (string.IsNullOrWhiteSpace(path)) return null;
        try { return DarkroomSkillGuide.LoadCustomSkillMarkdown(path); }
        catch { return null; }
    }

    public AgentVlmProviderConfig VlmConfig
    {
        get
        {
            lock (gate)
            {
                return new AgentVlmProviderConfig
                {
                    ProviderKind = AgentVlmProviderKindExtensions.ParseOrDefault(current.ProviderKind),
                    EndpointUrl = current.EndpointUrl,
                    ModelName = current.ModelName,
                    OfflineOnly = current.OfflineOnly,
                    CloudUploadConsentGranted = current.CloudUploadConsentGranted,
                    ApiKeyAccount = string.IsNullOrWhiteSpace(current.ApiKeyAccount) ? "darkroom_vlm_api_key" : current.ApiKeyAccount
                };
            }
        }
        set
        {
            ArgumentNullException.ThrowIfNull(value);
            Update(d => d with
            {
                ProviderKind = value.ProviderKind.ToWireString(),
                EndpointUrl = string.IsNullOrWhiteSpace(value.EndpointUrl) ? AgentVlmProviderConfig.Default.EndpointUrl : value.EndpointUrl.Trim(),
                ModelName = string.IsNullOrWhiteSpace(value.ModelName) ? AgentVlmProviderConfig.Default.ModelName : value.ModelName.Trim(),
                OfflineOnly = value.OfflineOnly,
                CloudUploadConsentGranted = value.CloudUploadConsentGranted,
                ApiKeyAccount = string.IsNullOrWhiteSpace(value.ApiKeyAccount) ? "darkroom_vlm_api_key" : value.ApiKeyAccount
            });
        }
    }

    public bool HasApiKey => !string.IsNullOrWhiteSpace(GetApiKey());

    public string? GetApiKey()
    {
        var account = VlmConfig.ApiKeyAccount;
        return secretStore.GetSecret(account);
    }

    public void SetApiKey(string apiKey)
    {
        var trimmed = apiKey?.Trim() ?? "";
        if (string.IsNullOrEmpty(trimmed))
        {
            ClearApiKey();
            return;
        }
        secretStore.SetSecret(VlmConfig.ApiKeyAccount, trimmed);
        Changed?.Invoke();
    }

    public void ClearApiKey()
    {
        secretStore.DeleteSecret(VlmConfig.ApiKeyAccount);
        Changed?.Invoke();
    }

    public void ResetCloudConsent()
    {
        Update(d => d with { CloudUploadConsentGranted = false });
    }

    private void Update(Func<PersistedDocument, PersistedDocument> mutator)
    {
        lock (gate)
        {
            var next = mutator(current);
            if (next == current) return;
            current = next;
            Directory.CreateDirectory(Path.GetDirectoryName(settingsFilePath)!);
            AtomicJson.Write(settingsFilePath, next);
        }
        Changed?.Invoke();
    }

    private PersistedDocument LoadFromDisk()
    {
        try
        {
            if (!File.Exists(settingsFilePath))
                return new PersistedDocument();
            var doc = AtomicJson.Read<PersistedDocument>(settingsFilePath);
            return doc ?? new PersistedDocument();
        }
        catch
        {
            return new PersistedDocument();
        }
    }
}
