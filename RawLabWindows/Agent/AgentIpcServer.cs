using System.Diagnostics;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Security.Cryptography;
using System.Security.Principal;
using System.Text;
using System.Text.Json;

namespace RawLab.Windows.Agent;

public interface IAgentWindowRpcHandler
{
    string? CurrentPhotoPath { get; }
    Dictionary<string, object?> HandleCapabilities();
    Task<Dictionary<string, object?>> HandleGetStateAsync(CancellationToken ct);
    Task<Dictionary<string, object?>> HandleApplyEditsAsync(JsonElement parameters, CancellationToken ct);
    Task<Dictionary<string, object?>> HandleRenderPreviewAsync(JsonElement parameters, CancellationToken ct);
    Task<Dictionary<string, object?>> HandleGetScopesAsync(JsonElement parameters, CancellationToken ct);
    Task<Dictionary<string, object?>> HandleSnapshotAsync(JsonElement parameters, CancellationToken ct);
    Task<Dictionary<string, object?>> HandleUndoAsync(JsonElement parameters, CancellationToken ct);
    Task<Dictionary<string, object?>> HandleReleaseAsync(JsonElement parameters, CancellationToken ct);
    Task<Dictionary<string, object?>> HandleStopAsync(JsonElement parameters, CancellationToken ct);
}

public sealed class AgentIpcServer : IDisposable
{
    public const int MaxFrameBytes = 16 * 1024 * 1024;
    private readonly AgentSessionController controller;
    private readonly IAgentWindowRpcHandler handler;
    private readonly string windowId;
    private readonly string directoryPath;
    private readonly string discoveryFilePath;
    private readonly string activeFilePath;
    private readonly string pipeName;
    private readonly string fullPipePath;
    private readonly string authToken;
    private readonly byte[] authTokenUtf8;
    private readonly int pid;
    private readonly long processStartMs;
    private readonly bool claimActiveWindowFile;

    private CancellationTokenSource? serverCts;
    private Task? acceptLoopTask;
    private bool started;
    private bool disposed;

    public AgentIpcServer(
        AgentSessionController controller,
        IAgentWindowRpcHandler handler,
        string? discoveryDirectoryOverride = null,
        bool claimActiveWindowFile = true)
    {
        this.controller = controller ?? throw new ArgumentNullException(nameof(controller));
        this.handler = handler ?? throw new ArgumentNullException(nameof(handler));
        this.claimActiveWindowFile = claimActiveWindowFile;
        windowId = controller.WindowId;
        pid = Environment.ProcessId;
        processStartMs = ReadProcessStartUnixMs();
        directoryPath = ResolveDiscoveryDirectory(discoveryDirectoryOverride);
        discoveryFilePath = Path.Combine(directoryPath, $"window-{windowId}.json");
        activeFilePath = Path.Combine(directoryPath, "active.json");
        pipeName = $"RawLab-Agent-v1-{pid}-{windowId}";
        fullPipePath = @"\\.\pipe\" + pipeName;
        authToken = GenerateSecureToken();
        authTokenUtf8 = Encoding.UTF8.GetBytes(authToken);
    }

    public string PipeName => pipeName;
    public string FullPipePath => fullPipePath;
    public string DiscoveryFilePath => discoveryFilePath;
    public string ActiveFilePath => activeFilePath;
    public string AuthToken => authToken;

    public static string ResolveDiscoveryDirectory(string? explicitOverride = null)
    {
        if (!string.IsNullOrWhiteSpace(explicitOverride))
            return Path.GetFullPath(explicitOverride);
        var env = Environment.GetEnvironmentVariable("RAWLAB_AGENT_IPC_DIR");
        if (!string.IsNullOrWhiteSpace(env))
            return Path.GetFullPath(env);
        var localAppData = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
        if (string.IsNullOrWhiteSpace(localAppData))
            localAppData = Path.GetTempPath();
        return Path.Combine(localAppData, "RawLab", "Agent");
    }

    public void Start()
    {
        if (disposed || started) return;
        EnsureSecureDirectory(directoryPath);
        SweepStaleDiscoveryFiles(directoryPath);
        WriteDiscoveryFiles(handler.CurrentPhotoPath);
        serverCts = new CancellationTokenSource();
        started = true;
        acceptLoopTask = Task.Run(() => AcceptLoopAsync(serverCts.Token), serverCts.Token);
    }

    public void UpdatePhotoPath(string? photoPath)
    {
        if (disposed || !started) return;
        WriteDiscoveryFiles(photoPath);
    }

    public void Stop()
    {
        if (!started) return;
        started = false;
        try { serverCts?.Cancel(); } catch { }
        try { acceptLoopTask?.Wait(TimeSpan.FromSeconds(1.5)); } catch { }
        RemoveDiscoveryFiles();
        serverCts?.Dispose();
        serverCts = null;
        acceptLoopTask = null;
    }

    public void Dispose()
    {
        if (disposed) return;
        disposed = true;
        Stop();
    }

    private async Task AcceptLoopAsync(CancellationToken ct)
    {
        while (!ct.IsCancellationRequested)
        {
            NamedPipeServerStream? pipe = null;
            try
            {
                pipe = CreateCurrentUserPipeServer(pipeName);
                await pipe.WaitForConnectionAsync(ct).ConfigureAwait(false);
                await HandleClientPipeAsync(pipe, ct).ConfigureAwait(false);
            }
            catch (OperationCanceledException)
            {
                break;
            }
            catch
            {
                await Task.Delay(50, ct).ConfigureAwait(false);
            }
            finally
            {
                if (pipe != null)
                {
                    try { pipe.Dispose(); } catch { }
                }
            }
        }
    }

    internal static NamedPipeServerStream CreateCurrentUserPipeServer(string name)
    {
        if (OperatingSystem.IsWindows())
        {
            var identity = WindowsIdentity.GetCurrent();
            var userSid = identity.User ?? throw new UnauthorizedAccessException("Cannot resolve current Windows user SID.");
            var security = new PipeSecurity();
            security.AddAccessRule(new PipeAccessRule(userSid, PipeAccessRights.FullControl, AccessControlType.Allow));
            return NamedPipeServerStreamAcl.Create(
                name,
                PipeDirection.InOut,
                maxNumberOfServerInstances: 1,
                PipeTransmissionMode.Byte,
                PipeOptions.Asynchronous,
                inBufferSize: 0,
                outBufferSize: 0,
                security);
        }
        return new NamedPipeServerStream(
            name,
            PipeDirection.InOut,
            1,
            PipeTransmissionMode.Byte,
            PipeOptions.Asynchronous | PipeOptions.CurrentUserOnly);
    }

    private async Task HandleClientPipeAsync(NamedPipeServerStream pipe, CancellationToken ct)
    {
        var authenticatedForConnection = false;
        using var reader = new StreamReader(pipe, new UTF8Encoding(false), detectEncodingFromByteOrderMarks: false, bufferSize: 8192, leaveOpen: true);
        await using var writer = new StreamWriter(pipe, new UTF8Encoding(false), bufferSize: 8192, leaveOpen: true) { AutoFlush = true, NewLine = "\n" };

        while (!ct.IsCancellationRequested && pipe.IsConnected)
        {
            var line = await ReadBoundedLineAsync(reader, MaxFrameBytes, ct).ConfigureAwait(false);
            if (line == null) break;
            if (string.IsNullOrWhiteSpace(line)) continue;

            var responseJson = await ProcessJsonRpcLineAsync(line, authenticatedForConnection,
                ok => authenticatedForConnection = ok, ct).ConfigureAwait(false);
            await writer.WriteLineAsync(responseJson.AsMemory(), ct).ConfigureAwait(false);
        }
    }

    private async Task<string> ProcessJsonRpcLineAsync(
        string line,
        bool authenticatedForConnection,
        Action<bool> setAuthenticated,
        CancellationToken ct)
    {
        JsonDocument? doc = null;
        object? requestId = null;
        try
        {
            doc = JsonDocument.Parse(line);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object)
                return SerializeError(null, AgentIpcErrorCode.InvalidRequest, "JSON-RPC request must be an object.");

            if (root.TryGetProperty("id", out var idEl))
                requestId = ExtractJsonId(idEl);

            if (!root.TryGetProperty("jsonrpc", out var vEl) || vEl.GetString() != "2.0" ||
                !root.TryGetProperty("method", out var mEl) || mEl.ValueKind != JsonValueKind.String)
            {
                return SerializeError(requestId, AgentIpcErrorCode.InvalidRequest, "Invalid JSON-RPC 2.0 envelope.");
            }

            var method = mEl.GetString()!;
            var hasParams = root.TryGetProperty("params", out var rawParams) && rawParams.ValueKind == JsonValueKind.Object;

            if (string.Equals(method, "auth.authenticate", StringComparison.Ordinal))
            {
                var tokenStr = hasParams && rawParams.TryGetProperty("token", out var tEl) && tEl.ValueKind == JsonValueKind.String
                    ? tEl.GetString()
                    : null;
                if (!ConstantTimeVerifyToken(tokenStr))
                {
                    return SerializeError(requestId, AgentIpcErrorCode.PermissionDenied, "Invalid authentication token.");
                }
                setAuthenticated(true);
                return SerializeResult(requestId, new { authenticated = true, window_id = windowId });
            }

            var perCallToken = ExtractPerCallToken(hasParams ? rawParams : default, hasParams);
            if (!authenticatedForConnection && !ConstantTimeVerifyToken(perCallToken))
            {
                return SerializeError(requestId, AgentIpcErrorCode.PermissionDenied, "Missing or invalid authentication token.");
            }
            if (perCallToken != null && !ConstantTimeVerifyToken(perCallToken))
            {
                return SerializeError(requestId, AgentIpcErrorCode.PermissionDenied, "Invalid authentication token.");
            }

            var effectiveParams = StripAuthFromParams(hasParams ? rawParams : default, hasParams);

            var result = method switch
            {
                "capabilities" => handler.HandleCapabilities(),
                "get_state" => await handler.HandleGetStateAsync(ct).ConfigureAwait(false),
                "apply_edits" => await handler.HandleApplyEditsAsync(effectiveParams, ct).ConfigureAwait(false),
                "render_preview" => await handler.HandleRenderPreviewAsync(effectiveParams, ct).ConfigureAwait(false),
                "get_scopes" => await handler.HandleGetScopesAsync(effectiveParams, ct).ConfigureAwait(false),
                "snapshot" => await handler.HandleSnapshotAsync(effectiveParams, ct).ConfigureAwait(false),
                "undo" => await handler.HandleUndoAsync(effectiveParams, ct).ConfigureAwait(false),
                "release" or "end_session" => await handler.HandleReleaseAsync(effectiveParams, ct).ConfigureAwait(false),
                "stop" => await handler.HandleStopAsync(effectiveParams, ct).ConfigureAwait(false),
                _ => throw new AgentRpcException(AgentIpcErrorCode.MethodNotFound, $"Method '{method}' not found.")
            };

            return SerializeResult(requestId, result);
        }
        catch (AgentRpcException rpcError)
        {
            return SerializeError(requestId, rpcError.Code, rpcError.Message, rpcError.ErrorData);
        }
        catch (JsonException jsonError)
        {
            return SerializeError(requestId, AgentIpcErrorCode.InvalidRequest, $"Invalid JSON payload: {jsonError.Message}");
        }
        catch (OperationCanceledException)
        {
            return SerializeError(requestId, AgentIpcErrorCode.UserRevoked, "Operation cancelled or stopped by user.");
        }
        catch (Exception error)
        {
            return SerializeError(requestId, AgentIpcErrorCode.InternalError, AgentSecretRedactor.Redact(error.Message));
        }
        finally
        {
            doc?.Dispose();
        }
    }

    private string? ExtractPerCallToken(JsonElement rawParams, bool hasParams)
    {
        if (!hasParams) return null;
        if (rawParams.TryGetProperty("_auth", out var authEl) && authEl.ValueKind == JsonValueKind.Object &&
            authEl.TryGetProperty("token", out var tokEl) && tokEl.ValueKind == JsonValueKind.String)
        {
            return tokEl.GetString();
        }
        return null;
    }

    private static JsonElement StripAuthFromParams(JsonElement rawParams, bool hasParams)
    {
        if (!hasParams)
        {
            using var emptyDoc = JsonDocument.Parse("{}");
            return emptyDoc.RootElement.Clone();
        }
        if (!rawParams.TryGetProperty("_auth", out _))
            return rawParams.Clone();

        var dict = new Dictionary<string, JsonElement>();
        foreach (var prop in rawParams.EnumerateObject())
        {
            if (prop.Name == "_auth") continue;
            dict[prop.Name] = prop.Value.Clone();
        }
        return JsonSerializer.SerializeToElement(dict);
    }

    private bool ConstantTimeVerifyToken(string? candidate)
    {
        if (string.IsNullOrEmpty(candidate)) return false;
        var candidateBytes = Encoding.UTF8.GetBytes(candidate);
        if (candidateBytes.Length != authTokenUtf8.Length) return false;
        return CryptographicOperations.FixedTimeEquals(candidateBytes, authTokenUtf8);
    }

    private static async Task<string?> ReadBoundedLineAsync(StreamReader reader, int maxBytes, CancellationToken ct)
    {
        var sb = new StringBuilder();
        var buffer = new char[1];
        var approxBytes = 0;
        while (true)
        {
            var read = await reader.ReadAsync(buffer, ct).ConfigureAwait(false);
            if (read == 0)
                return sb.Length > 0 ? sb.ToString() : null;
            var ch = buffer[0];
            if (ch == '\n')
                return sb.ToString().TrimEnd('\r');
            sb.Append(ch);
            approxBytes += ch < 0x80 ? 1 : 4;
            if (approxBytes > maxBytes)
                throw new AgentRpcException(AgentIpcErrorCode.InvalidRequest, $"NDJSON line exceeds {maxBytes} byte limit.");
        }
    }

    public static void SweepStaleDiscoveryFiles(string dir)
    {
        if (!Directory.Exists(dir)) return;
        foreach (var file in Directory.EnumerateFiles(dir, "*.json"))
        {
            var name = Path.GetFileName(file);
            if (!name.StartsWith("window-", StringComparison.OrdinalIgnoreCase) &&
                !string.Equals(name, "active.json", StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }
            try
            {
                var json = File.ReadAllText(file);
                var rec = JsonSerializer.Deserialize<AgentDiscoveryRecord>(json);
                if (rec == null || !IsProcessAlive(rec.Pid, rec.ProcessStartMs))
                {
                    File.Delete(file);
                }
            }
            catch
            {
                try { File.Delete(file); } catch { }
            }
        }
    }

    public static bool IsProcessAlive(int pid, long expectedStartMs)
    {
        if (pid <= 0) return false;
        try
        {
            using var proc = Process.GetProcessById(pid);
            if (proc.HasExited) return false;
            if (expectedStartMs > 0)
            {
                var actualMs = new DateTimeOffset(proc.StartTime.ToUniversalTime()).ToUnixTimeMilliseconds();
                if (Math.Abs(actualMs - expectedStartMs) > 5000)
                    return false;
            }
            return true;
        }
        catch
        {
            return false;
        }
    }

    private void WriteDiscoveryFiles(string? photoPath)
    {
        EnsureSecureDirectory(directoryPath);
        var record = new AgentDiscoveryRecord
        {
            Version = 1,
            Pid = pid,
            Endpoint = fullPipePath,
            Token = authToken,
            WindowId = windowId,
            ActivePhotoPath = photoPath,
            StartedAtMs = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds(),
            ProcessStartMs = processStartMs,
            Transport = "named_pipe"
        };
        WriteSecureJsonFile(discoveryFilePath, record);
        if (claimActiveWindowFile)
            WriteSecureJsonFile(activeFilePath, record);
    }

    private void RemoveDiscoveryFiles()
    {
        try
        {
            if (File.Exists(discoveryFilePath)) File.Delete(discoveryFilePath);
        }
        catch { }

        if (claimActiveWindowFile && File.Exists(activeFilePath))
        {
            try
            {
                var json = File.ReadAllText(activeFilePath);
                var rec = JsonSerializer.Deserialize<AgentDiscoveryRecord>(json);
                if (rec == null || (rec.Pid == pid && string.Equals(rec.WindowId, windowId, StringComparison.Ordinal)))
                    File.Delete(activeFilePath);
            }
            catch { }
        }
    }

    private static void EnsureSecureDirectory(string path)
    {
        Directory.CreateDirectory(path);
        if (!OperatingSystem.IsWindows()) return;
        try
        {
            var identity = WindowsIdentity.GetCurrent();
            if (identity.User == null) return;
            var dirInfo = new DirectoryInfo(path);
            var ds = new DirectorySecurity();
            ds.SetAccessRuleProtection(isProtected: true, preserveInheritance: false);
            ds.AddAccessRule(new FileSystemAccessRule(
                identity.User,
                FileSystemRights.FullControl,
                InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit,
                PropagationFlags.None,
                AccessControlType.Allow));
            dirInfo.SetAccessControl(ds);
        }
        catch { }
    }

    private static void WriteSecureJsonFile(string targetPath, AgentDiscoveryRecord record)
    {
        var tmp = targetPath + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            var bytes = JsonSerializer.SerializeToUtf8Bytes(record, new JsonSerializerOptions { WriteIndented = true });
            File.WriteAllBytes(tmp, bytes);
            if (OperatingSystem.IsWindows())
            {
                try
                {
                    var identity = WindowsIdentity.GetCurrent();
                    if (identity.User != null)
                    {
                        var fi = new FileInfo(tmp);
                        var fs = new FileSecurity();
                        fs.SetAccessRuleProtection(isProtected: true, preserveInheritance: false);
                        fs.AddAccessRule(new FileSystemAccessRule(identity.User, FileSystemRights.FullControl, AccessControlType.Allow));
                        fi.SetAccessControl(fs);
                    }
                }
                catch { }
            }
            File.Move(tmp, targetPath, overwrite: true);
        }
        finally
        {
            if (File.Exists(tmp)) File.Delete(tmp);
        }
    }

    private static string GenerateSecureToken()
    {
        var bytes = RandomNumberGenerator.GetBytes(32);
        return Convert.ToBase64String(bytes).TrimEnd('=').Replace('+', '-').Replace('/', '_');
    }

    private static long ReadProcessStartUnixMs()
    {
        try
        {
            using var proc = Process.GetCurrentProcess();
            return new DateTimeOffset(proc.StartTime.ToUniversalTime()).ToUnixTimeMilliseconds();
        }
        catch
        {
            return DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
        }
    }

    private static object? ExtractJsonId(JsonElement el) => el.ValueKind switch
    {
        JsonValueKind.String => el.GetString(),
        JsonValueKind.Number when el.TryGetInt64(out var l) => l,
        JsonValueKind.Number => el.GetDouble(),
        _ => null
    };

    private static string SerializeResult(object? id, object result) =>
        JsonSerializer.Serialize(new Dictionary<string, object?>
        {
            ["jsonrpc"] = "2.0",
            ["id"] = id,
            ["result"] = result
        });

    private string SerializeError(object? id, AgentIpcErrorCode code, string message, IReadOnlyDictionary<string, object?>? data = null)
    {
        var mergedData = new Dictionary<string, object?>(StringComparer.Ordinal);
        if (data != null)
        {
            foreach (var (k, v) in data)
                mergedData[k] = v;
        }
        if (!mergedData.ContainsKey("reason"))
            mergedData["reason"] = code.ToReason();
        if (!mergedData.ContainsKey("window_id"))
            mergedData["window_id"] = windowId;

        var err = new Dictionary<string, object?>
        {
            ["code"] = (int)code,
            ["message"] = message,
            ["data"] = mergedData
        };
        return JsonSerializer.Serialize(new Dictionary<string, object?>
        {
            ["jsonrpc"] = "2.0",
            ["id"] = id,
            ["error"] = err
        });
    }
}
