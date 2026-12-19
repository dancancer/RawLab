using System.Text.Json;
using System.Text.Json.Nodes;

namespace RawLab.Windows;

public sealed record AnalogHighlightRecoverySettings(
    bool Enabled = false,
    double Radius = 8.0,
    double Saturation = 2.0,
    double ClipStart = 0.95);

public sealed record OpticalDiffusionSettings(
    bool Enabled = false,
    string Family = "Shadow-Retaining Mist",
    string Preset = "Light 1/4",
    double Intensity = 1.0,
    double? FocalMm = null,
    string EdgeMode = "mirrored",
    double EdgeGain = 1.0,
    double HighlightBoostEv = 0.0,
    AnalogHighlightRecoverySettings? HighlightRecovery = null)
{
    public static readonly OpticalDiffusionSettings Default = new();
    private static readonly HashSet<string> KnownRootKeys = new(StringComparer.Ordinal)
    {
        "enabled", "family", "preset", "intensity", "focal_mm",
        "edge_mode", "edge_gain", "highlight_boost_ev", "highlight_recovery"
    };
    private static readonly HashSet<string> KnownRecoveryKeys = new(StringComparer.Ordinal)
    {
        "enabled", "radius", "saturation", "clip_start"
    };
    public AnalogHighlightRecoverySettings Recovery => HighlightRecovery ?? new();

    public bool IsDefault(JsonElement? existing = null)
    {
        var rec = Recovery;
        var defRec = Default.Recovery;
        if (Enabled || !string.Equals(Family, Default.Family, StringComparison.Ordinal) ||
            !string.Equals(Preset, Default.Preset, StringComparison.Ordinal) ||
            Math.Abs(Intensity - Default.Intensity) > 1e-9 ||
            FocalMm.HasValue ||
            !string.Equals(EdgeMode, Default.EdgeMode, StringComparison.Ordinal) ||
            Math.Abs(EdgeGain - Default.EdgeGain) > 1e-9 ||
            Math.Abs(HighlightBoostEv - Default.HighlightBoostEv) > 1e-9 ||
            rec.Enabled ||
            Math.Abs(rec.Radius - defRec.Radius) > 1e-9 ||
            Math.Abs(rec.Saturation - defRec.Saturation) > 1e-9 ||
            Math.Abs(rec.ClipStart - defRec.ClipStart) > 1e-9)
        {
            return false;
        }
        return !HasUnknownKeys(existing);
    }

    public JsonElement? ToNormalizedJsonElement(JsonElement? existing = null) =>
        IsDefault(existing) ? null : ToJsonElement(existing);

    private static bool HasUnknownKeys(JsonElement? existing)
    {
        if (existing is not { ValueKind: JsonValueKind.Object } obj) return false;
        foreach (var prop in obj.EnumerateObject())
        {
            if (!KnownRootKeys.Contains(prop.Name)) return true;
        }
        if (obj.TryGetProperty("highlight_recovery", out var hr) && hr.ValueKind == JsonValueKind.Object)
        {
            foreach (var prop in hr.EnumerateObject())
            {
                if (!KnownRecoveryKeys.Contains(prop.Name)) return true;
            }
        }
        return false;
    }

    public static OpticalDiffusionSettings FromJson(JsonElement? element)
    {
        if (element is not { ValueKind: JsonValueKind.Object } obj)
            return Default;

        static bool GetBool(JsonElement o, string name, bool def) =>
            o.TryGetProperty(name, out var p) && (p.ValueKind is JsonValueKind.True or JsonValueKind.False) ? p.GetBoolean() : def;
        static string GetStr(JsonElement o, string name, string def) =>
            o.TryGetProperty(name, out var p) && p.ValueKind == JsonValueKind.String ? (p.GetString() ?? def) : def;
        static double GetNum(JsonElement o, string name, double def, double min, double max) =>
            o.TryGetProperty(name, out var p) && p.ValueKind == JsonValueKind.Number && double.IsFinite(p.GetDouble())
                ? Math.Clamp(p.GetDouble(), min, max) : def;

        double? focal = null;
        if (obj.TryGetProperty("focal_mm", out var fp) && fp.ValueKind == JsonValueKind.Number && double.IsFinite(fp.GetDouble()))
        {
            var v = fp.GetDouble();
            if (v > 1.0) focal = Math.Clamp(v, 12.0, 300.0);
        }

        var edge = GetStr(obj, "edge_mode", "mirrored");
        if (edge is not ("mirrored" or "repeated" or "vignette")) edge = "mirrored";

        AnalogHighlightRecoverySettings? hr = null;
        if (obj.TryGetProperty("highlight_recovery", out var hro) && hro.ValueKind == JsonValueKind.Object)
        {
            hr = new AnalogHighlightRecoverySettings(
                Enabled: GetBool(hro, "enabled", false),
                Radius: GetNum(hro, "radius", 8.0, 1.0, 32.0),
                Saturation: GetNum(hro, "saturation", 2.0, 0.0, 3.0),
                ClipStart: GetNum(hro, "clip_start", 0.95, 0.5, 8.0));
        }

        return new OpticalDiffusionSettings(
            Enabled: GetBool(obj, "enabled", false),
            Family: GetStr(obj, "family", "Shadow-Retaining Mist"),
            Preset: GetStr(obj, "preset", "Light 1/4"),
            Intensity: GetNum(obj, "intensity", 1.0, 0.0, 3.0),
            FocalMm: focal,
            EdgeMode: edge,
            EdgeGain: GetNum(obj, "edge_gain", 1.0, 0.0, 3.0),
            HighlightBoostEv: GetNum(obj, "highlight_boost_ev", 0.0, 0.0, 4.0),
            HighlightRecovery: hr);
    }

    public JsonElement ToJsonElement(JsonElement? existing = null)
    {
        var obj = existing is { ValueKind: JsonValueKind.Object } prev
            ? (JsonNode.Parse(prev.GetRawText()) as JsonObject ?? new JsonObject())
            : new JsonObject();

        obj["enabled"] = Enabled;
        obj["family"] = Family;
        obj["preset"] = Preset;
        obj["intensity"] = Math.Clamp(Intensity, 0.0, 3.0);
        if (FocalMm is { } fm && double.IsFinite(fm)) obj["focal_mm"] = Math.Clamp(fm, 12.0, 300.0);
        else obj.Remove("focal_mm");
        obj["edge_mode"] = EdgeMode is ("mirrored" or "repeated" or "vignette") ? EdgeMode : "mirrored";
        obj["edge_gain"] = Math.Clamp(EdgeGain, 0.0, 3.0);
        obj["highlight_boost_ev"] = Math.Clamp(HighlightBoostEv, 0.0, 4.0);

        var rec = Recovery;
        var hrObj = obj["highlight_recovery"] as JsonObject ?? new JsonObject();
        hrObj["enabled"] = rec.Enabled;
        hrObj["radius"] = Math.Clamp(rec.Radius, 1.0, 32.0);
        hrObj["saturation"] = Math.Clamp(rec.Saturation, 0.0, 3.0);
        hrObj["clip_start"] = Math.Clamp(rec.ClipStart, 0.5, 8.0);
        obj["highlight_recovery"] = hrObj;

        using var doc = JsonDocument.Parse(obj.ToJsonString());
        return doc.RootElement.Clone();
    }
}

public sealed record AnalogHalationSettings(
    bool Enabled = false,
    double Amount = 0.65,
    double ThresholdEv = 1.6,
    double RadiusScale = 1.0,
    double AmberRatio = 0.26);

public sealed record AnalogGrainSettings(
    bool Enabled = false,
    double Amount = 1.0,
    double Iso = 0.0,
    double? ChromaCoupling = null,
    double ExposureCoupling = 1.0,
    uint? Seed = null);

public sealed record AnalogLabSettings(
    double Vibrance = 0.0,
    double Density = 0.0,
    double Separation = 0.0);

public sealed record AnalogAcutanceSettings(
    bool Enabled = false,
    double Amount = 0.25,
    double Radius = 1.5,
    double Ringing = 0.25);

public sealed record AnalogNegativeScanSettings(
    double RedNm = 650.0,
    double GreenNm = 545.0,
    double BlueNm = 450.0,
    double BandwidthNm = 40.0,
    string AutoWb = "off",
    double ExposureEv = 0.0,
    double Contrast = 1.0,
    double Cyan = 0.0,
    double Magenta = 0.0,
    double Yellow = 0.0)
{
    public static readonly AnalogNegativeScanSettings Default = new();
    public bool IsDefault =>
        Math.Abs(RedNm - Default.RedNm) <= 1e-9 &&
        Math.Abs(GreenNm - Default.GreenNm) <= 1e-9 &&
        Math.Abs(BlueNm - Default.BlueNm) <= 1e-9 &&
        Math.Abs(BandwidthNm - Default.BandwidthNm) <= 1e-9 &&
        string.Equals(AutoWb, Default.AutoWb, StringComparison.Ordinal) &&
        Math.Abs(ExposureEv - Default.ExposureEv) <= 1e-9 &&
        Math.Abs(Contrast - Default.Contrast) <= 1e-9 &&
        Math.Abs(Cyan - Default.Cyan) <= 1e-9 &&
        Math.Abs(Magenta - Default.Magenta) <= 1e-9 &&
        Math.Abs(Yellow - Default.Yellow) <= 1e-9;
}

public sealed record FilmEmulsionSettings(
    bool Enabled = false,
    string Stock = "Portra 160",
    string PrintProfile = "auto",
    string Format = "35mm",
    double Strength = 1.0,
    double ExposureEv = 0.0,
    AnalogHalationSettings? Halation = null,
    AnalogGrainSettings? Grain = null,
    AnalogLabSettings? Lab = null,
    AnalogAcutanceSettings? Acutance = null,
    string OutputMode = "print",
    AnalogNegativeScanSettings? NegativeScan = null)
{
    public static readonly FilmEmulsionSettings Default = new();
    public static readonly IReadOnlyList<string> StandardFormats = ["8mm", "16mm", "35mm", "120", "65mm"];
    public static readonly HashSet<string> ValidFormats = new(StringComparer.Ordinal)
    {
        "8mm", "16mm", "35mm", "135", "120", "645", "65mm", "6x7", "4x5"
    };
    public static readonly HashSet<string> ValidOutputModes = new(StringComparer.Ordinal)
    {
        "print", "negative_scan"
    };
    public static readonly HashSet<string> ValidScanAutoWbModes = new(StringComparer.Ordinal)
    {
        "off", "smaller_cast"
    };
    private static readonly HashSet<string> KnownRootKeys = new(StringComparer.Ordinal)
    {
        "enabled", "stock", "print_profile", "format", "strength", "exposure_ev",
        "halation", "grain", "lab", "acutance", "output_mode", "negative_scan"
    };
    private static readonly HashSet<string> KnownHalationKeys = new(StringComparer.Ordinal)
    {
        "enabled", "amount", "threshold_ev", "radius_scale", "amber_ratio"
    };
    private static readonly HashSet<string> KnownGrainKeys = new(StringComparer.Ordinal)
    {
        "enabled", "amount", "iso", "chroma_coupling", "exposure_coupling", "seed"
    };
    private static readonly HashSet<string> KnownLabKeys = new(StringComparer.Ordinal)
    {
        "vibrance", "density", "separation"
    };
    private static readonly HashSet<string> KnownAcutanceKeys = new(StringComparer.Ordinal)
    {
        "enabled", "amount", "radius", "ringing"
    };
    private static readonly HashSet<string> KnownNegativeScanKeys = new(StringComparer.Ordinal)
    {
        "red_nm", "green_nm", "blue_nm", "bandwidth_nm",
        "auto_wb", "exposure_ev", "contrast", "cyan", "magenta", "yellow"
    };

    public AnalogHalationSettings EffectiveHalation => Halation ?? new();
    public AnalogGrainSettings EffectiveGrain => Grain ?? new();
    public AnalogLabSettings EffectiveLab => Lab ?? new();
    public AnalogAcutanceSettings EffectiveAcutance => Acutance ?? new();
    public AnalogNegativeScanSettings EffectiveNegativeScan => NegativeScan ?? new();
    public bool UsesNegativeScan =>
        string.Equals(OutputMode, "negative_scan", StringComparison.Ordinal) ||
        !EffectiveNegativeScan.IsDefault;

    public bool IsDefault(JsonElement? existing = null)
    {
        var hal = EffectiveHalation;
        var defHal = Default.EffectiveHalation;
        var gr = EffectiveGrain;
        var defGr = Default.EffectiveGrain;
        var lb = EffectiveLab;
        var defLb = Default.EffectiveLab;
        var ac = EffectiveAcutance;
        var defAc = Default.EffectiveAcutance;

        if (Enabled ||
            !string.Equals(Stock, Default.Stock, StringComparison.Ordinal) ||
            !string.Equals(PrintProfile, Default.PrintProfile, StringComparison.Ordinal) ||
            !string.Equals(Format, Default.Format, StringComparison.Ordinal) ||
            Math.Abs(Strength - Default.Strength) > 1e-9 ||
            Math.Abs(ExposureEv - Default.ExposureEv) > 1e-9 ||
            hal.Enabled ||
            Math.Abs(hal.Amount - defHal.Amount) > 1e-9 ||
            Math.Abs(hal.ThresholdEv - defHal.ThresholdEv) > 1e-9 ||
            Math.Abs(hal.RadiusScale - defHal.RadiusScale) > 1e-9 ||
            Math.Abs(hal.AmberRatio - defHal.AmberRatio) > 1e-9 ||
            gr.Enabled ||
            Math.Abs(gr.Amount - defGr.Amount) > 1e-9 ||
            Math.Abs(gr.Iso - defGr.Iso) > 1e-9 ||
            gr.ChromaCoupling.HasValue ||
            Math.Abs(gr.ExposureCoupling - defGr.ExposureCoupling) > 1e-9 ||
            gr.Seed.HasValue ||
            Math.Abs(lb.Vibrance - defLb.Vibrance) > 1e-9 ||
            Math.Abs(lb.Density - defLb.Density) > 1e-9 ||
            Math.Abs(lb.Separation - defLb.Separation) > 1e-9 ||
            ac.Enabled ||
            Math.Abs(ac.Amount - defAc.Amount) > 1e-9 ||
            Math.Abs(ac.Radius - defAc.Radius) > 1e-9 ||
            Math.Abs(ac.Ringing - defAc.Ringing) > 1e-9 ||
            UsesNegativeScan)
        {
            return false;
        }
        return !HasUnknownKeys(existing);
    }

    public JsonElement? ToNormalizedJsonElement(JsonElement? existing = null) =>
        IsDefault(existing) ? null : ToJsonElement(existing);

    private static bool HasUnknownKeys(JsonElement? existing)
    {
        if (existing is not { ValueKind: JsonValueKind.Object } obj) return false;
        foreach (var prop in obj.EnumerateObject())
        {
            if (!KnownRootKeys.Contains(prop.Name)) return true;
        }
        static bool SubHasUnknown(JsonElement root, string name, HashSet<string> allowed)
        {
            if (!root.TryGetProperty(name, out var child) || child.ValueKind != JsonValueKind.Object) return false;
            foreach (var prop in child.EnumerateObject())
            {
                if (!allowed.Contains(prop.Name)) return true;
            }
            return false;
        }
        return SubHasUnknown(obj, "halation", KnownHalationKeys) ||
               SubHasUnknown(obj, "grain", KnownGrainKeys) ||
               SubHasUnknown(obj, "lab", KnownLabKeys) ||
               SubHasUnknown(obj, "acutance", KnownAcutanceKeys) ||
               SubHasUnknown(obj, "negative_scan", KnownNegativeScanKeys);
    }

    public bool UsesProAdvanced
    {
        get
        {
            var lab = EffectiveLab;
            var ac = EffectiveAcutance;
            return Math.Abs(lab.Vibrance) > 1e-4 || Math.Abs(lab.Density) > 1e-4 ||
                   Math.Abs(lab.Separation) > 1e-4 || (ac.Enabled && ac.Amount > 1e-4);
        }
    }

    public static FilmEmulsionSettings FromJson(JsonElement? element)
    {
        if (element is not { ValueKind: JsonValueKind.Object } obj)
            return Default;

        static bool GetBool(JsonElement o, string name, bool def) =>
            o.TryGetProperty(name, out var p) && (p.ValueKind is JsonValueKind.True or JsonValueKind.False) ? p.GetBoolean() : def;
        static string GetStr(JsonElement o, string name, string def) =>
            o.TryGetProperty(name, out var p) && p.ValueKind == JsonValueKind.String ? (p.GetString() ?? def) : def;
        static double GetNum(JsonElement o, string name, double def, double min, double max) =>
            o.TryGetProperty(name, out var p) && p.ValueKind == JsonValueKind.Number && double.IsFinite(p.GetDouble())
                ? Math.Clamp(p.GetDouble(), min, max) : def;

        var fmt = GetStr(obj, "format", "35mm");
        if (!ValidFormats.Contains(fmt)) fmt = "35mm";

        AnalogHalationSettings? hal = null;
        if (obj.TryGetProperty("halation", out var ho) && ho.ValueKind == JsonValueKind.Object)
        {
            hal = new AnalogHalationSettings(
                Enabled: GetBool(ho, "enabled", false),
                Amount: GetNum(ho, "amount", 0.65, 0.0, 2.5),
                ThresholdEv: GetNum(ho, "threshold_ev", 1.6, -1.0, 5.0),
                RadiusScale: GetNum(ho, "radius_scale", 1.0, 0.25, 4.0),
                AmberRatio: GetNum(ho, "amber_ratio", 0.26, 0.0, 1.0));
        }

        AnalogGrainSettings? grain = null;
        if (obj.TryGetProperty("grain", out var go) && go.ValueKind == JsonValueKind.Object)
        {
            double? chroma = null;
            if (go.TryGetProperty("chroma_coupling", out var cp) && cp.ValueKind == JsonValueKind.Number && double.IsFinite(cp.GetDouble()))
                chroma = Math.Clamp(cp.GetDouble(), 0.0, 1.0);
            uint? seed = null;
            if (go.TryGetProperty("seed", out var sp) && sp.ValueKind == JsonValueKind.Number && sp.TryGetUInt32(out var sv))
                seed = sv;
            grain = new AnalogGrainSettings(
                Enabled: GetBool(go, "enabled", false),
                Amount: GetNum(go, "amount", 1.0, 0.0, 2.5),
                Iso: GetNum(go, "iso", 0.0, 0.0, 6400.0),
                ChromaCoupling: chroma,
                ExposureCoupling: GetNum(go, "exposure_coupling", 1.0, 0.0, 2.0),
                Seed: seed);
        }

        AnalogLabSettings? lab = null;
        if (obj.TryGetProperty("lab", out var lo) && lo.ValueKind == JsonValueKind.Object)
        {
            lab = new AnalogLabSettings(
                Vibrance: GetNum(lo, "vibrance", 0.0, -1.0, 1.0),
                Density: GetNum(lo, "density", 0.0, -1.0, 1.0),
                Separation: GetNum(lo, "separation", 0.0, -1.0, 1.0));
        }

        AnalogAcutanceSettings? ac = null;
        if (obj.TryGetProperty("acutance", out var ao) && ao.ValueKind == JsonValueKind.Object)
        {
            ac = new AnalogAcutanceSettings(
                Enabled: GetBool(ao, "enabled", false),
                Amount: GetNum(ao, "amount", 0.25, 0.0, 1.5),
                Radius: GetNum(ao, "radius", 1.5, 0.4, 6.0),
                Ringing: GetNum(ao, "ringing", 0.25, 0.0, 1.0));
        }

        var outputMode = GetStr(obj, "output_mode", "print");
        if (!ValidOutputModes.Contains(outputMode)) outputMode = "print";

        AnalogNegativeScanSettings? ns = null;
        if (obj.TryGetProperty("negative_scan", out var nso) && nso.ValueKind == JsonValueKind.Object)
        {
            var awb = GetStr(nso, "auto_wb", "off");
            if (!ValidScanAutoWbModes.Contains(awb)) awb = "off";
            ns = new AnalogNegativeScanSettings(
                RedNm: GetNum(nso, "red_nm", 650.0, 590.0, 700.0),
                GreenNm: GetNum(nso, "green_nm", 545.0, 500.0, 590.0),
                BlueNm: GetNum(nso, "blue_nm", 450.0, 410.0, 495.0),
                BandwidthNm: GetNum(nso, "bandwidth_nm", 40.0, 10.0, 100.0),
                AutoWb: awb,
                ExposureEv: GetNum(nso, "exposure_ev", 0.0, -4.0, 4.0),
                Contrast: GetNum(nso, "contrast", 1.0, 0.5, 2.0),
                Cyan: GetNum(nso, "cyan", 0.0, -1.0, 1.0),
                Magenta: GetNum(nso, "magenta", 0.0, -1.0, 1.0),
                Yellow: GetNum(nso, "yellow", 0.0, -1.0, 1.0));
        }

        return new FilmEmulsionSettings(
            Enabled: GetBool(obj, "enabled", false),
            Stock: GetStr(obj, "stock", "Portra 160"),
            PrintProfile: GetStr(obj, "print_profile", "auto"),
            Format: fmt,
            Strength: GetNum(obj, "strength", 1.0, 0.0, 1.0),
            ExposureEv: GetNum(obj, "exposure_ev", 0.0, -4.0, 4.0),
            Halation: hal,
            Grain: grain,
            Lab: lab,
            Acutance: ac,
            OutputMode: outputMode,
            NegativeScan: ns);
    }

    public JsonElement ToJsonElement(JsonElement? existing = null)
    {
        var obj = existing is { ValueKind: JsonValueKind.Object } prev
            ? (JsonNode.Parse(prev.GetRawText()) as JsonObject ?? new JsonObject())
            : new JsonObject();

        obj["enabled"] = Enabled;
        obj["stock"] = Stock;
        obj["print_profile"] = PrintProfile;
        obj["format"] = ValidFormats.Contains(Format) ? Format : "35mm";
        obj["strength"] = Math.Clamp(Strength, 0.0, 1.0);
        obj["exposure_ev"] = Math.Clamp(ExposureEv, -4.0, 4.0);

        var hal = EffectiveHalation;
        var ho = obj["halation"] as JsonObject ?? new JsonObject();
        ho["enabled"] = hal.Enabled;
        ho["amount"] = Math.Clamp(hal.Amount, 0.0, 2.5);
        ho["threshold_ev"] = Math.Clamp(hal.ThresholdEv, -1.0, 5.0);
        ho["radius_scale"] = Math.Clamp(hal.RadiusScale, 0.25, 4.0);
        ho["amber_ratio"] = Math.Clamp(hal.AmberRatio, 0.0, 1.0);
        obj["halation"] = ho;

        var gr = EffectiveGrain;
        var go = obj["grain"] as JsonObject ?? new JsonObject();
        go["enabled"] = gr.Enabled;
        go["amount"] = Math.Clamp(gr.Amount, 0.0, 2.5);
        go["iso"] = Math.Clamp(gr.Iso, 0.0, 6400.0);
        if (gr.ChromaCoupling is { } ch && double.IsFinite(ch)) go["chroma_coupling"] = Math.Clamp(ch, 0.0, 1.0);
        else go.Remove("chroma_coupling");
        go["exposure_coupling"] = Math.Clamp(gr.ExposureCoupling, 0.0, 2.0);
        if (gr.Seed is { } seedVal) go["seed"] = seedVal;
        obj["grain"] = go;

        var lb = EffectiveLab;
        var lo = obj["lab"] as JsonObject ?? new JsonObject();
        lo["vibrance"] = Math.Clamp(lb.Vibrance, -1.0, 1.0);
        lo["density"] = Math.Clamp(lb.Density, -1.0, 1.0);
        lo["separation"] = Math.Clamp(lb.Separation, -1.0, 1.0);
        obj["lab"] = lo;

        var ac = EffectiveAcutance;
        var ao = obj["acutance"] as JsonObject ?? new JsonObject();
        ao["enabled"] = ac.Enabled;
        ao["amount"] = Math.Clamp(ac.Amount, 0.0, 1.5);
        ao["radius"] = Math.Clamp(ac.Radius, 0.4, 6.0);
        ao["ringing"] = Math.Clamp(ac.Ringing, 0.0, 1.0);
        obj["acutance"] = ao;

        if (UsesNegativeScan)
        {
            obj["output_mode"] = ValidOutputModes.Contains(OutputMode) ? OutputMode : "print";
            var ns = EffectiveNegativeScan;
            if (!ns.IsDefault)
            {
                var nso = obj["negative_scan"] as JsonObject ?? new JsonObject();
                nso["red_nm"] = Math.Clamp(ns.RedNm, 590.0, 700.0);
                nso["green_nm"] = Math.Clamp(ns.GreenNm, 500.0, 590.0);
                nso["blue_nm"] = Math.Clamp(ns.BlueNm, 410.0, 495.0);
                nso["bandwidth_nm"] = Math.Clamp(ns.BandwidthNm, 10.0, 100.0);
                nso["auto_wb"] = ValidScanAutoWbModes.Contains(ns.AutoWb) ? ns.AutoWb : "off";
                nso["exposure_ev"] = Math.Clamp(ns.ExposureEv, -4.0, 4.0);
                nso["contrast"] = Math.Clamp(ns.Contrast, 0.5, 2.0);
                nso["cyan"] = Math.Clamp(ns.Cyan, -1.0, 1.0);
                nso["magenta"] = Math.Clamp(ns.Magenta, -1.0, 1.0);
                nso["yellow"] = Math.Clamp(ns.Yellow, -1.0, 1.0);
                obj["negative_scan"] = nso;
            }
            else
            {
                obj.Remove("negative_scan");
            }
        }
        else
        {
            obj.Remove("output_mode");
            obj.Remove("negative_scan");
        }

        using var doc = JsonDocument.Parse(obj.ToJsonString());
        return doc.RootElement.Clone();
    }
}

public sealed record AnalogDiffusionCatalogItem(string Family, string Preset, int Scales, string Tier)
{
    public bool IsFree => string.Equals(Tier, "free", StringComparison.OrdinalIgnoreCase);
}

public sealed record AnalogStockCatalogItem(
    string Name,
    string System,
    string DefaultPrint,
    bool Monochrome,
    bool Reversal,
    double NativeIso,
    double GrainFactor,
    string Tier,
    string DisplayName = "",
    bool UnbackedHalation = false,
    double HalationDefaultAmount = 0.65,
    double HalationDefaultAmber = 0.26)
{
    public bool IsFree => string.Equals(Tier, "free", StringComparison.OrdinalIgnoreCase);
    public string EffectiveDisplayName => string.IsNullOrEmpty(DisplayName) ? Name : DisplayName;
}

public sealed record AnalogCatalog(
    IReadOnlyList<AnalogDiffusionCatalogItem> Diffusion,
    IReadOnlyList<AnalogStockCatalogItem> Stocks,
    IReadOnlyList<string> Prints,
    IReadOnlyList<string> Formats)
{
    public IReadOnlyList<string> DiffusionFamilies =>
        Diffusion.Select(d => d.Family).Distinct(StringComparer.Ordinal).ToList();

    public IReadOnlyList<AnalogDiffusionCatalogItem> PresetsForFamily(string family) =>
        Diffusion.Where(d => string.Equals(d.Family, family, StringComparison.Ordinal)).ToList();

    public AnalogDiffusionCatalogItem? FindDiffusion(string family, string preset) =>
        Diffusion.FirstOrDefault(d =>
            string.Equals(d.Family, family, StringComparison.Ordinal) &&
            string.Equals(d.Preset, preset, StringComparison.Ordinal));

    public AnalogStockCatalogItem? FindStock(string name) =>
        Stocks.FirstOrDefault(s => string.Equals(s.Name, name, StringComparison.Ordinal));
}
