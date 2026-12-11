using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;

namespace RawLab.Windows;

public static class AnalogBridge
{
    private static readonly object LicenseLock = new();
    private static readonly object CatalogLock = new();
    private static bool restoredOnce;
    private static string? licenseFilePath;
    private static AnalogCatalog? cachedCatalog;

    public static bool IsAvailable
    {
        get
        {
            try
            {
                return Native.sony2fuji_analog_available(out _) != 0;
            }
            catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException or BadImageFormatException)
            {
                return false;
            }
        }
    }

    public static uint Capabilities
    {
        get
        {
            try
            {
                return Native.sony2fuji_analog_available(out var caps) != 0 ? caps : 0u;
            }
            catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException or BadImageFormatException)
            {
                return 0u;
            }
        }
    }

    public static void RestorePersistedLicenseIfNeeded(string? persistedPath = null)
    {
        lock (LicenseLock)
        {
            if (!string.IsNullOrWhiteSpace(persistedPath))
                licenseFilePath = persistedPath;
            if (restoredOnce) return;
            restoredOnce = true;
            if (!IsAvailable) return;
            var token = ReadPersistedTokenLocked();
            if (!string.IsNullOrWhiteSpace(token))
            {
                TryActivateNative(token, out _);
            }
        }
    }

    public static AnalogCatalog? Catalog()
    {
        if (!IsAvailable) return null;
        lock (CatalogLock)
        {
            if (cachedCatalog != null) return cachedCatalog;
            try
            {
                if (Native.sony2fuji_analog_copy_catalog_json(out var ptr) != 0 || ptr == IntPtr.Zero)
                    return null;
                string? json;
                try
                {
                    json = Marshal.PtrToStringUTF8(ptr);
                }
                finally
                {
                    Native.sony2fuji_analog_free_string(ptr);
                }
                if (string.IsNullOrWhiteSpace(json)) return null;
                cachedCatalog = ParseCatalog(json);
                return cachedCatalog;
            }
            catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException or JsonException)
            {
                return null;
            }
        }
    }

    public static AnalogLicenseStatus LicenseStatus()
    {
        lock (LicenseLock)
        {
            if (!restoredOnce)
            {
                restoredOnce = true;
                if (IsAvailable)
                {
                    var token = ReadPersistedTokenLocked();
                    if (!string.IsNullOrWhiteSpace(token)) TryActivateNative(token, out _);
                }
            }
            if (!IsAvailable) return AnalogLicenseStatus.Unlicensed;
            try
            {
                if (Native.sony2fuji_analog_copy_license_status_json(out var ptr) != 0 || ptr == IntPtr.Zero)
                    return AnalogLicenseStatus.Unlicensed;
                string? json;
                try
                {
                    json = Marshal.PtrToStringUTF8(ptr);
                }
                finally
                {
                    Native.sony2fuji_analog_free_string(ptr);
                }
                return ParseLicenseStatus(json);
            }
            catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException or JsonException)
            {
                return AnalogLicenseStatus.Unlicensed;
            }
        }
    }

    // 激活成功但系统凭据库存不下授权码时返回的原因码，界面据此单独提示。
    public const string CredentialStoreUnavailableReason = "credential_store_unavailable";

    public static (bool Ok, AnalogLicenseStatus Status) ActivateLicense(string rawToken)
    {
        var token = rawToken?.Trim() ?? "";
        if (token.Length == 0)
            return (false, AnalogLicenseStatus.Unlicensed with { Reason = "empty_token" });

        lock (LicenseLock)
        {
            restoredOnce = true;
            if (!IsAvailable)
                return (false, AnalogLicenseStatus.Unlicensed with { Reason = "unavailable" });
            var ok = TryActivateNative(token, out var status);
            if (!ok || !status.Licensed) return (false, status);
            if (!WritePersistedTokenLocked(token))
            {
                // 凭据库不可用时不留明文，也不让本次会话处于已授权状态。
                try { _ = Native.sony2fuji_analog_clear_license(); }
                catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException) { }
                return (false, AnalogLicenseStatus.Unlicensed with { Reason = CredentialStoreUnavailableReason });
            }
            return (true, status);
        }
    }

    public static void ClearLicense()
    {
        lock (LicenseLock)
        {
            restoredOnce = true;
            DeletePersistedTokenLocked();
            if (!IsAvailable) return;
            try
            {
                _ = Native.sony2fuji_analog_clear_license();
            }
            catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException)
            {
            }
        }
    }

    public static void TrimMemory()
    {
        if (!IsAvailable) return;
        try
        {
            Native.sony2fuji_analog_trim_memory();
        }
        catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException)
        {
        }
    }

    public static bool RequiresProLicenseForExport(
        OpticalDiffusionSettings diffusion,
        FilmEmulsionSettings film,
        AnalogCatalog? catalog,
        AnalogLicenseStatus status)
    {
        if (status.Licensed) return false;
        if (diffusion.Enabled)
        {
            var item = catalog?.FindDiffusion(diffusion.Family, diffusion.Preset);
            if (item == null || !item.IsFree) return true;
        }
        if (film.Enabled)
        {
            if (film.UsesProAdvanced) return true;
            var item = catalog?.FindStock(film.Stock);
            if (item == null || !item.IsFree) return true;
        }
        return false;
    }

    private static bool TryActivateNative(string token, out AnalogLicenseStatus status)
    {
        status = AnalogLicenseStatus.Unlicensed;
        try
        {
            var rc = Native.sony2fuji_analog_activate_license(token, out var ptr);
            string? json = null;
            if (ptr != IntPtr.Zero)
            {
                try { json = Marshal.PtrToStringUTF8(ptr); }
                finally { Native.sony2fuji_analog_free_string(ptr); }
            }
            status = ParseLicenseStatus(json);
            return rc == 0 && status.Licensed;
        }
        catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException or JsonException)
        {
            return false;
        }
    }

    private static AnalogCatalog ParseCatalog(string json)
    {
        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        var diffusion = new List<AnalogDiffusionCatalogItem>();
        if (root.TryGetProperty("diffusion", out var da) && da.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in da.EnumerateArray())
            {
                diffusion.Add(new AnalogDiffusionCatalogItem(
                    Family: item.TryGetProperty("family", out var f) ? (f.GetString() ?? "") : "",
                    Preset: item.TryGetProperty("preset", out var p) ? (p.GetString() ?? "") : "",
                    Scales: item.TryGetProperty("scales", out var sc) && sc.TryGetInt32(out var s) ? s : 0,
                    Tier: item.TryGetProperty("tier", out var t) ? (t.GetString() ?? "pro") : "pro"));
            }
        }
        var stocks = new List<AnalogStockCatalogItem>();
        if (root.TryGetProperty("stocks", out var sa) && sa.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in sa.EnumerateArray())
            {
                stocks.Add(new AnalogStockCatalogItem(
                    Name: item.TryGetProperty("name", out var n) ? (n.GetString() ?? "") : "",
                    System: item.TryGetProperty("system", out var sys) ? (sys.GetString() ?? "") : "",
                    DefaultPrint: item.TryGetProperty("default_print", out var dp) ? (dp.GetString() ?? "auto") : "auto",
                    Monochrome: item.TryGetProperty("monochrome", out var m) && m.ValueKind == JsonValueKind.True,
                    Reversal: item.TryGetProperty("reversal", out var r) && r.ValueKind == JsonValueKind.True,
                    NativeIso: item.TryGetProperty("native_iso", out var iso) && iso.ValueKind == JsonValueKind.Number ? iso.GetDouble() : 400.0,
                    GrainFactor: item.TryGetProperty("grain_factor", out var gf) && gf.ValueKind == JsonValueKind.Number ? gf.GetDouble() : 1.0,
                    Tier: item.TryGetProperty("tier", out var t) ? (t.GetString() ?? "pro") : "pro"));
            }
        }
        var prints = new List<string>();
        if (root.TryGetProperty("prints", out var pa) && pa.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in pa.EnumerateArray())
            {
                if (item.ValueKind == JsonValueKind.String && item.GetString() is { Length: > 0 } name)
                    prints.Add(name);
            }
        }
        var formats = new List<string>();
        if (root.TryGetProperty("formats", out var fa) && fa.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in fa.EnumerateArray())
            {
                if (item.ValueKind == JsonValueKind.String && item.GetString() is { Length: > 0 } fmt)
                    formats.Add(fmt);
            }
        }
        return new AnalogCatalog(diffusion, stocks, prints, formats);
    }

    private static AnalogLicenseStatus ParseLicenseStatus(string? json)
    {
        if (string.IsNullOrWhiteSpace(json)) return AnalogLicenseStatus.Unlicensed;
        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        return new AnalogLicenseStatus(
            Licensed: root.TryGetProperty("licensed", out var l) && l.ValueKind == JsonValueKind.True,
            Edition: root.TryGetProperty("edition", out var ed) && ed.ValueKind == JsonValueKind.String ? (ed.GetString() ?? "free") : "free",
            Uid: root.TryGetProperty("uid", out var u) && u.ValueKind == JsonValueKind.String ? u.GetString() : null,
            MaxMajor: root.TryGetProperty("max_major", out var mm) && mm.ValueKind == JsonValueKind.Number && mm.TryGetInt32(out var mi) ? mi : null,
            IssuedAt: root.TryGetProperty("issued_at", out var ia) && ia.ValueKind == JsonValueKind.Number && ia.TryGetInt64(out var il) ? il : null,
            ExpiresAt: root.TryGetProperty("expires_at", out var ea) && ea.ValueKind == JsonValueKind.Number && ea.TryGetInt64(out var el) ? el : null,
            Reason: root.TryGetProperty("reason", out var r) && r.ValueKind == JsonValueKind.String ? (r.GetString() ?? "") : "");
    }

    private static string ResolveLicenseFilePathLocked() =>
        !string.IsNullOrWhiteSpace(licenseFilePath) ? licenseFilePath! : AppPaths.Default.AnalogLicensePath;

    private static readonly byte[] DpapiEntropy = Encoding.UTF8.GetBytes("RawLab.Analog.OfflineLicense.v1");

    private static Func<byte[], byte[]?> SystemProtect => OperatingSystem.IsWindows() ? ProtectDpapi : static _ => null;
    private static Func<byte[], byte[]?> SystemUnprotect => OperatingSystem.IsWindows() ? UnprotectDpapi : static _ => null;

    internal static byte[]? ProtectForTests(byte[] input) => SystemProtect(input);
    internal static byte[]? UnprotectForTests(byte[] input) => SystemUnprotect(input);

    private static string? ReadPersistedTokenLocked() => ReadProtectedToken(ResolveLicenseFilePathLocked(), SystemUnprotect);

    private static bool WritePersistedTokenLocked(string token) => TryWriteProtectedToken(ResolveLicenseFilePathLocked(), token, SystemProtect);

    // 授权码只允许以系统凭据库（DPAPI）加密后落盘；解不开的文件（含遗留明文）一律删除并按未激活处理。
    internal static string? ReadProtectedToken(string path, Func<byte[], byte[]?> unprotect)
    {
        try
        {
            if (!File.Exists(path)) return null;
            var raw = File.ReadAllBytes(path);
            var token = raw.Length == 0 ? null : unprotect(raw) is { } bytes ? Encoding.UTF8.GetString(bytes).Trim() : null;
            if (!string.IsNullOrEmpty(token)) return token;
            File.Delete(path);
            return null;
        }
        catch
        {
            return null;
        }
    }

    // 加密失败即返回 false 且不写任何文件，调用方据此让激活失败；绝不降级写明文。
    internal static bool TryWriteProtectedToken(string path, string token, Func<byte[], byte[]?> protect)
    {
        string? tmp = null;
        try
        {
            var payload = protect(Encoding.UTF8.GetBytes(token));
            if (payload == null || payload.Length == 0) return false;
            var dir = Path.GetDirectoryName(path);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            tmp = path + ".tmp." + Guid.NewGuid().ToString("N")[..8];
            File.WriteAllBytes(tmp, payload);
            File.Move(tmp, path, overwrite: true);
            return true;
        }
        catch
        {
            try { if (tmp != null) File.Delete(tmp); } catch { }
            return false;
        }
    }

    private static void DeletePersistedTokenLocked()
    {
        try
        {
            var path = ResolveLicenseFilePathLocked();
            if (File.Exists(path)) File.Delete(path);
        }
        catch
        {
        }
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
        int dwFlags,
        out DataBlob pDataOut);

    [DllImport("crypt32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool CryptUnprotectData(
        ref DataBlob pDataIn,
        IntPtr ppszDataDescr,
        ref DataBlob pOptionalEntropy,
        IntPtr pvReserved,
        IntPtr pPromptStruct,
        int dwFlags,
        out DataBlob pDataOut);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr LocalFree(IntPtr hMem);

    private static byte[]? ProtectDpapi(byte[] input)
    {
        var inHandle = GCHandle.Alloc(input, GCHandleType.Pinned);
        var entHandle = GCHandle.Alloc(DpapiEntropy, GCHandleType.Pinned);
        try
        {
            var inBlob = new DataBlob { cbData = input.Length, pbData = inHandle.AddrOfPinnedObject() };
            var entBlob = new DataBlob { cbData = DpapiEntropy.Length, pbData = entHandle.AddrOfPinnedObject() };
            if (!CryptProtectData(ref inBlob, "RawLab Analog License", ref entBlob, IntPtr.Zero, IntPtr.Zero, 0x01 /* CRYPTPROTECT_UI_FORBIDDEN */, out var outBlob))
                return null;
            try
            {
                var result = new byte[outBlob.cbData];
                Marshal.Copy(outBlob.pbData, result, 0, outBlob.cbData);
                return result;
            }
            finally
            {
                if (outBlob.pbData != IntPtr.Zero) LocalFree(outBlob.pbData);
            }
        }
        catch
        {
            return null;
        }
        finally
        {
            inHandle.Free();
            entHandle.Free();
        }
    }

    private static byte[]? UnprotectDpapi(byte[] input)
    {
        var inHandle = GCHandle.Alloc(input, GCHandleType.Pinned);
        var entHandle = GCHandle.Alloc(DpapiEntropy, GCHandleType.Pinned);
        try
        {
            var inBlob = new DataBlob { cbData = input.Length, pbData = inHandle.AddrOfPinnedObject() };
            var entBlob = new DataBlob { cbData = DpapiEntropy.Length, pbData = entHandle.AddrOfPinnedObject() };
            if (!CryptUnprotectData(ref inBlob, IntPtr.Zero, ref entBlob, IntPtr.Zero, IntPtr.Zero, 0x01, out var outBlob))
                return null;
            try
            {
                var result = new byte[outBlob.cbData];
                Marshal.Copy(outBlob.pbData, result, 0, outBlob.cbData);
                return result;
            }
            finally
            {
                if (outBlob.pbData != IntPtr.Zero) LocalFree(outBlob.pbData);
            }
        }
        catch
        {
            return null;
        }
        finally
        {
            inHandle.Free();
            entHandle.Free();
        }
    }
}
