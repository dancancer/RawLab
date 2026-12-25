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

    // 简写 adjustments 只覆盖明确点名的滑块；命中已有图层 id 时，未点名的滑块与色调曲线必须保留。
    private static LocalMaskAdjustments ParseShorthandMaskAdjustments(JsonElement adjEl, LocalMaskAdjustments? existing = null)
    {
        var baseAdj = existing ?? new LocalMaskAdjustments();

        double ReadOrKeep(string key, double min, double max, double fallback, double scale = 1.0, string? alt = null, string? alt2 = null)
        {
            var raw = ReadNumber(adjEl, key, double.NaN);
            if (!double.IsFinite(raw) && alt != null) raw = ReadNumber(adjEl, alt, double.NaN);
            if (!double.IsFinite(raw) && alt2 != null) raw = ReadNumber(adjEl, alt2, double.NaN);
            return double.IsFinite(raw) ? Math.Clamp(raw, min, max) * scale : fallback;
        }

        var toneCurve = baseAdj.ToneCurve;
        if (adjEl.TryGetProperty("tone_curve", out var tcEl) && tcEl.ValueKind == JsonValueKind.Object)
        {
            try
            {
                var parsedCurve = tcEl.Deserialize<ToneCurveShape>();
                if (parsedCurve != null && parsedCurve.IsValid) toneCurve = parsedCurve;
            }
            catch { }
        }

        return new LocalMaskAdjustments(
            ExposureEv: ReadOrKeep("exposure_ev", -4, 4, baseAdj.ExposureEv, alt: "light.exposure", alt2: "exposure"),
            Contrast: ReadOrKeep("contrast", -100, 100, baseAdj.Contrast, scale: 0.01, alt: "light.contrast"),
            Highlights: ReadOrKeep("highlights", -100, 100, baseAdj.Highlights, scale: -0.01, alt: "light.highlights"),
            Shadows: ReadOrKeep("shadows", -100, 100, baseAdj.Shadows, scale: 0.01, alt: "light.shadows"),
            BlackPoint: ReadOrKeep("black_point", -100, 100, baseAdj.BlackPoint, scale: 0.01, alt: "tone.black_point"),
            WhitePoint: ReadOrKeep("white_point", -100, 100, baseAdj.WhitePoint, scale: 0.01, alt: "tone.white_point"),
            Temperature: ReadOrKeep("temperature", -100, 100, baseAdj.Temperature),
            Tint: ReadOrKeep("tint", -100, 100, baseAdj.Tint),
            Saturation: ReadOrKeep("saturation", -100, 100, baseAdj.Saturation, scale: 0.01, alt: "color.saturation"),
            HueShift: ReadOrKeep("hue_shift", -180, 180, baseAdj.HueShift),
            Texture: ReadOrKeep("texture", -100, 100, baseAdj.Texture, scale: 0.01, alt: "effects.texture"),
            Clarity: ReadOrKeep("clarity", -100, 100, baseAdj.Clarity, scale: 0.01, alt: "effects.clarity"),
            Dehaze: ReadOrKeep("dehaze", -100, 100, baseAdj.Dehaze, scale: 0.01, alt: "effects.dehaze"),
            Sharpening: ReadOrKeep("sharpening", -100, 100, baseAdj.Sharpening, scale: 0.01, alt: "detail.sharpening"),
            Denoise: ReadOrKeep("denoise", 0, 100, baseAdj.Denoise, scale: 0.01),
            ToneCurve: toneCurve);
    }
}
