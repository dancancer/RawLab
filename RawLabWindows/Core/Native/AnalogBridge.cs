using System.Runtime.InteropServices;
using System.Text.Json;

namespace RawLab.Windows;

public static class AnalogBridge
{
    private static readonly object CatalogLock = new();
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

    internal static AnalogCatalog ParseCatalog(string json)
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
                var stockName = item.TryGetProperty("name", out var n) ? (n.GetString() ?? "") : "";
                var rawDisplay = item.TryGetProperty("display_name", out var dn) ? (dn.GetString() ?? "") : "";
                stocks.Add(new AnalogStockCatalogItem(
                    Name: stockName,
                    System: item.TryGetProperty("system", out var sys) ? (sys.GetString() ?? "") : "",
                    DefaultPrint: item.TryGetProperty("default_print", out var dp) ? (dp.GetString() ?? "auto") : "auto",
                    Monochrome: item.TryGetProperty("monochrome", out var m) && m.ValueKind == JsonValueKind.True,
                    Reversal: item.TryGetProperty("reversal", out var r) && r.ValueKind == JsonValueKind.True,
                    NativeIso: item.TryGetProperty("native_iso", out var iso) && iso.ValueKind == JsonValueKind.Number ? iso.GetDouble() : 400.0,
                    GrainFactor: item.TryGetProperty("grain_factor", out var gf) && gf.ValueKind == JsonValueKind.Number ? gf.GetDouble() : 1.0,
                    Tier: item.TryGetProperty("tier", out var t) ? (t.GetString() ?? "pro") : "pro",
                    DisplayName: string.IsNullOrEmpty(rawDisplay) ? stockName : rawDisplay,
                    UnbackedHalation: item.TryGetProperty("unbacked_halation", out var uh) && uh.ValueKind == JsonValueKind.True,
                    HalationDefaultAmount: item.TryGetProperty("halation_default_amount", out var ha) && ha.ValueKind == JsonValueKind.Number ? ha.GetDouble() : 0.65,
                    HalationDefaultAmber: item.TryGetProperty("halation_default_amber", out var hb) && hb.ValueKind == JsonValueKind.Number ? hb.GetDouble() : 0.26));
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
}
