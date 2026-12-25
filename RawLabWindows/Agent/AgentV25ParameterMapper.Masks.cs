using System.Text.Json;

namespace RawLab.Windows.Agent;

public static partial class AgentV25ParameterMapper
{
    private static LocalMaskLayer? FindUniqueStoredLayer(LocalMaskStackSettings? stored, string layerId)
    {
        if (stored == null || string.IsNullOrEmpty(layerId)) return null;
        LocalMaskLayer? found = null;
        foreach (var layer in stored.Layers)
        {
            if (layer.Id != layerId) continue;
            if (found != null) return null;
            found = layer;
        }
        return found;
    }

    // 只有完整正式层（含 components，且命中已有图层时还须带 enabled/inverted/amount）才走严格解码，
    // 防止局部简写补丁被误当成全量覆盖，同时保证画笔层与正式数值无损保留。
    private static bool TryReadCanonicalLayer(JsonElement item, LocalMaskLayer? existing, out LocalMaskLayer layer)
    {
        layer = null!;
        if (!item.TryGetProperty("components", out var compsEl) || compsEl.ValueKind != JsonValueKind.Array)
            return false;
        if (existing != null &&
            (!item.TryGetProperty("enabled", out _) || !item.TryGetProperty("inverted", out _) || !item.TryGetProperty("amount", out _)))
            return false;
        try
        {
            var parsed = JsonSerializer.Deserialize<LocalMaskStackSettings>($"{{\"layers\":[{item.GetRawText()}]}}");
            if (parsed != null && parsed.IsValid && parsed.Layers.Count == 1)
            {
                layer = parsed.Layers[0];
                return true;
            }
        }
        catch { }
        return false;
    }

    private static bool NamesShapeJson(JsonElement el)
    {
        if (el.TryGetProperty("kind", out var kindEl) && kindEl.ValueKind != JsonValueKind.Null)
        {
            return kindEl.ValueKind == JsonValueKind.String && kindEl.GetString() is
                "linear" or "linear_gradient" or "radial" or "radial_gradient" or "brush"
                or "luminance_range" or "color_range" or "low_sat_protect";
        }
        return el.TryGetProperty("linear", out _) || el.TryGetProperty("radial", out _) || el.TryGetProperty("brush", out _)
            || el.TryGetProperty("luminance_range", out _) || el.TryGetProperty("color_range", out _) || el.TryGetProperty("low_sat_protect", out _);
    }

    private static bool HasInlineShapeFields(JsonElement el)
    {
        foreach (var prop in el.EnumerateObject())
        {
            if (!LayerKeys.Contains(prop.Name))
                return true;
        }
        return false;
    }

    private static bool TryBuildShorthandBrush(
        JsonElement el, string id, LocalMaskOp op, bool enabled, bool inverted, double opacity, out LocalMaskComponent? component)
    {
        component = null;
        if (!el.TryGetProperty("brush", out var brushEl) || brushEl.ValueKind != JsonValueKind.Object ||
            !brushEl.TryGetProperty("strokes", out var strokesEl) || strokesEl.ValueKind != JsonValueKind.Array)
            return false;

        var strokes = new List<LocalMaskBrushStroke>();
        foreach (var sEl in strokesEl.EnumerateArray())
        {
            if (sEl.ValueKind != JsonValueKind.Object ||
                !sEl.TryGetProperty("points", out var ptsEl) || ptsEl.ValueKind != JsonValueKind.Array)
                continue;
            var pts = new List<LocalMaskPoint>();
            foreach (var ptEl in ptsEl.EnumerateArray())
            {
                if (ptEl.ValueKind != JsonValueKind.Object) continue;
                pts.Add(new LocalMaskPoint(
                    Math.Clamp(ReadNumber(ptEl, "x", 0.5), -2.0, 3.0),
                    Math.Clamp(ReadNumber(ptEl, "y", 0.5), -2.0, 3.0)));
            }
            if (pts.Count == 0) continue;
            strokes.Add(new LocalMaskBrushStroke(
                pts,
                Math.Clamp(ReadNumber(sEl, "radius", 0.05), 0.001, 0.5),
                Math.Clamp(ReadNumber(sEl, "feather", 50.0), 0.0, 100.0),
                Math.Clamp(ReadNumber(sEl, "flow", 100.0), 0.0, 100.0),
                Math.Clamp(ReadNumber(sEl, "density", 100.0), 0.0, 100.0),
                ReadBool(sEl, "auto_mask", defaultValue: false),
                ReadBool(sEl, "erase", defaultValue: false)));
        }
        if (strokes.Count == 0) return false;
        var built = new LocalMaskComponent(LocalMaskComponentKind.Brush, id, op, enabled, inverted, opacity,
            brush: new LocalMaskBrushParams(strokes));
        if (!built.IsValid) return false;
        component = built;
        return true;
    }

    // 简写 adjustments 只覆盖明确点名的滑块；命中已有图层 id 时，未点名的滑块与色调曲线必须保留。
    // 带点号的 UI 键（如 light.contrast）始终按百分制解析；仅纯名（如 contrast）允许 -1..1 规范值；light.exposure 保持 EV。
    private static LocalMaskAdjustments ParseShorthandMaskAdjustments(JsonElement adjEl, LocalMaskAdjustments? existing = null)
    {
        var baseAdj = existing ?? new LocalMaskAdjustments();

        double ReadOrKeep(string key, double min, double max, double fallback, string? alt = null, string? alt2 = null)
        {
            var raw = ReadNumber(adjEl, key, double.NaN);
            if (!double.IsFinite(raw) && alt != null) raw = ReadNumber(adjEl, alt, double.NaN);
            if (!double.IsFinite(raw) && alt2 != null) raw = ReadNumber(adjEl, alt2, double.NaN);
            return double.IsFinite(raw) ? Math.Clamp(raw, min, max) : fallback;
        }

        double ReadUnitOrKeep(string dotKey, string plainKey, double fallback, bool invertPercent = false)
        {
            var dotRaw = ReadNumber(adjEl, dotKey, double.NaN);
            if (double.IsFinite(dotRaw))
                return Math.Clamp((invertPercent ? -dotRaw : dotRaw) / 100.0, -1.0, 1.0);
            var plainRaw = ReadNumber(adjEl, plainKey, double.NaN);
            if (!double.IsFinite(plainRaw)) return fallback;
            var scaled = Math.Abs(plainRaw) > 1.0 ? (invertPercent ? -plainRaw : plainRaw) / 100.0 : plainRaw;
            return Math.Clamp(scaled, -1.0, 1.0);
        }

        double ReadDenoiseOrKeep(double fallback)
        {
            var raw = ReadNumber(adjEl, "denoise", double.NaN);
            if (!double.IsFinite(raw)) return fallback;
            var scaled = raw > 1.0 ? raw / 100.0 : raw;
            return Math.Clamp(scaled, 0.0, 1.0);
        }

        var toneCurve = baseAdj.ToneCurve;
        if (adjEl.TryGetProperty("tone_curve", out var tcEl) && tcEl.ValueKind == JsonValueKind.Object)
        {
            try
            {
                var parsedCurve = tcEl.Deserialize<ToneCurveShape>();
                if (parsedCurve != null) toneCurve = parsedCurve;
            }
            catch { }
        }

        return new LocalMaskAdjustments(
            ExposureEv: ReadOrKeep("light.exposure", -4, 4, baseAdj.ExposureEv, alt: "exposure_ev", alt2: "exposure"),
            Contrast: ReadUnitOrKeep("light.contrast", "contrast", baseAdj.Contrast),
            Highlights: ReadUnitOrKeep("light.highlights", "highlights", baseAdj.Highlights, invertPercent: true),
            Shadows: ReadUnitOrKeep("light.shadows", "shadows", baseAdj.Shadows),
            BlackPoint: ReadUnitOrKeep("tone.black_point", "black_point", baseAdj.BlackPoint),
            WhitePoint: ReadUnitOrKeep("tone.white_point", "white_point", baseAdj.WhitePoint),
            Temperature: ReadOrKeep("temperature", -100, 100, baseAdj.Temperature),
            Tint: ReadOrKeep("tint", -100, 100, baseAdj.Tint),
            Saturation: ReadUnitOrKeep("color.saturation", "saturation", baseAdj.Saturation),
            HueShift: ReadOrKeep("hue_shift", -180, 180, baseAdj.HueShift),
            Texture: ReadUnitOrKeep("effects.texture", "texture", baseAdj.Texture),
            Clarity: ReadUnitOrKeep("effects.clarity", "clarity", baseAdj.Clarity),
            Dehaze: ReadUnitOrKeep("effects.dehaze", "dehaze", baseAdj.Dehaze),
            Sharpening: ReadUnitOrKeep("detail.sharpening", "sharpening", baseAdj.Sharpening),
            Denoise: ReadDenoiseOrKeep(baseAdj.Denoise),
            ToneCurve: toneCurve);
    }
}
