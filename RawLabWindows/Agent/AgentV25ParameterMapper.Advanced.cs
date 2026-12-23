using System.Text.Json;
using System.Text.Json.Nodes;

namespace RawLab.Windows.Agent;

public static partial class AgentV25ParameterMapper
{
    private static readonly Dictionary<string, string> AdvancedFriendlyAliases = new(StringComparer.OrdinalIgnoreCase)
    {
        ["curve"] = "light.curve",
        ["calibration"] = "color.calibration",
        ["point_color"] = "color.point_color",
        ["selective_color"] = "color.selective_color",
        ["masks"] = "local.masks",
        ["temperature_kelvin"] = "color.white_balance.temperature_kelvin",
        ["wb_mode"] = "color.white_balance.mode",
        ["straighten"] = "geometry.straighten_degrees",
        ["crop_x"] = "geometry.crop.x",
        ["crop_y"] = "geometry.crop.y",
        ["crop_width"] = "geometry.crop.width",
        ["crop_height"] = "geometry.crop.height",
        ["perspective_horizontal"] = "geometry.perspective.horizontal",
        ["perspective_vertical"] = "geometry.perspective.vertical"
    };

    private static string ResolveAdvancedAlias(string key) =>
        AdvancedFriendlyAliases.TryGetValue(key, out var canonical) ? canonical : key;

    private static void MergeAdvancedSnapshot(Adjustments s, Dictionary<string, object?> ui)
    {
        var fx = s.EditingEffects;
        ui["effects.grain.tone_curve"] = fx.GrainToneCurve.WireValue();
        ui["effects.grain.format_preset"] = fx.GrainFormatPreset.WireValue();

        var cal = s.Calibration;
        ui["color.calibration.shadow_tint"] = Math.Round(cal.ShadowTint, 2);
        ui["color.calibration.red_hue"] = Math.Round(cal.RedHue, 2);
        ui["color.calibration.red_saturation"] = Math.Round(cal.RedSaturation, 2);
        ui["color.calibration.green_hue"] = Math.Round(cal.GreenHue, 2);
        ui["color.calibration.green_saturation"] = Math.Round(cal.GreenSaturation, 2);
        ui["color.calibration.blue_hue"] = Math.Round(cal.BlueHue, 2);
        ui["color.calibration.blue_saturation"] = Math.Round(cal.BlueSaturation, 2);

        var grading = s.ColorGrading;
        ui["color.grading.shadows"] = WheelToDict(grading.Shadows);
        ui["color.grading.midtones"] = WheelToDict(grading.Midtones);
        ui["color.grading.highlights"] = WheelToDict(grading.Highlights);
        ui["color.grading.global"] = WheelToDict(grading.Global);
        ui["color.grading.blending"] = Math.Round(grading.Blending, 2);
        ui["color.grading.balance"] = Math.Round(grading.Balance, 2);

        var curve = s.EditingCurve;
        ui["light.curve"] = JsonSerializer.SerializeToElement(curve);
        ui["light.curve.apply_to_luminosity"] = curve.ApplyToLuminosity;
        ui["light.curve.parametric"] = ParametricToDict(curve.Parametric);

        if (!s.PointColor.IsDefault)
            ui["color.point_color"] = JsonSerializer.SerializeToElement(s.PointColor);
        if (!s.SelectiveColor.IsDefault)
            ui["color.selective_color"] = JsonSerializer.SerializeToElement(s.SelectiveColor);

        ui["color.bw.enabled"] = s.BwMixer.Enabled;
        ui["color.bw.mixer"] = new Dictionary<string, object?>(StringComparer.Ordinal)
        {
            ["red"] = Math.Round(s.BwMixer.Mixer.Red, 2),
            ["orange"] = Math.Round(s.BwMixer.Mixer.Orange, 2),
            ["yellow"] = Math.Round(s.BwMixer.Mixer.Yellow, 2),
            ["green"] = Math.Round(s.BwMixer.Mixer.Green, 2),
            ["aqua"] = Math.Round(s.BwMixer.Mixer.Aqua, 2),
            ["blue"] = Math.Round(s.BwMixer.Mixer.Blue, 2),
            ["purple"] = Math.Round(s.BwMixer.Mixer.Purple, 2),
            ["magenta"] = Math.Round(s.BwMixer.Mixer.Magenta, 2)
        };

        ui["geometry.lens.defringe_purple_amount"] = Math.Round(s.Lens.DefringePurpleAmount, 2);
        ui["geometry.lens.defringe_purple_hue"] = Math.Round(s.Lens.DefringePurpleHue, 2);
        ui["geometry.lens.defringe_green_amount"] = Math.Round(s.Lens.DefringeGreenAmount, 2);
        ui["geometry.lens.defringe_green_hue"] = Math.Round(s.Lens.DefringeGreenHue, 2);

        var g = s.Geometry;
        ui["geometry.crop.x"] = Math.Round(g.CropX * 100.0, 3);
        ui["geometry.crop.y"] = Math.Round(g.CropY * 100.0, 3);
        ui["geometry.crop.width"] = Math.Round(g.CropWidth * 100.0, 3);
        ui["geometry.crop.height"] = Math.Round(g.CropHeight * 100.0, 3);
        ui["geometry.quarter_turns"] = g.QuarterTurns;
        ui["geometry.flip_horizontal"] = g.FlipHorizontal;
        ui["geometry.flip_vertical"] = g.FlipVertical;
        ui["geometry.straighten_degrees"] = Math.Round(g.StraightenDegrees, 3);
        ui["geometry.perspective.horizontal"] = Math.Round(g.PerspectiveHorizontal * 100.0, 3);
        ui["geometry.perspective.vertical"] = Math.Round(g.PerspectiveVertical * 100.0, 3);
    }

    private static bool IsAdvancedFieldWhitelisted(string key, out double? uiMin, out double? uiMax, out bool hdrSupported)
    {
        uiMin = null;
        uiMax = null;
        hdrSupported = false;

        switch (key)
        {
            case "effects.grain.tone_curve":
            case "effects.grain.format_preset":
            case "light.curve":
            case "light.curve.apply_to_luminosity":
            case "light.curve.parametric":
            case "color.grading.shadows":
            case "color.grading.midtones":
            case "color.grading.highlights":
            case "color.grading.global":
            case "color.point_color":
            case "color.selective_color":
            case "color.bw.enabled":
            case "color.bw.mixer":
                return true;
            case "color.grading.blending":
                uiMin = 0.0; uiMax = 100.0; return true;
            case "color.grading.balance":
                uiMin = -100.0; uiMax = 100.0; return true;
            case "color.calibration.shadow_tint":
            case "color.calibration.red_hue":
            case "color.calibration.red_saturation":
            case "color.calibration.green_hue":
            case "color.calibration.green_saturation":
            case "color.calibration.blue_hue":
            case "color.calibration.blue_saturation":
                uiMin = -100.0; uiMax = 100.0; return true;
            case "geometry.lens.defringe_purple_amount":
            case "geometry.lens.defringe_green_amount":
                uiMin = 0.0; uiMax = 20.0; return true;
            case "geometry.lens.defringe_purple_hue":
            case "geometry.lens.defringe_green_hue":
                uiMin = 0.0; uiMax = 100.0; return true;
            default:
                return false;
        }
    }

    private static bool IsAdvancedBooleanField(string key) =>
        key is "light.curve.apply_to_luminosity" or "color.bw.enabled"
            or "geometry.flip_horizontal" or "geometry.flip_vertical";

    private static bool IsGeometryField(string key) =>
        key is "geometry.crop.x" or "geometry.crop.y" or "geometry.crop.width" or "geometry.crop.height"
            or "geometry.quarter_turns" or "geometry.flip_horizontal" or "geometry.flip_vertical"
            or "geometry.straighten_degrees" or "geometry.perspective.horizontal" or "geometry.perspective.vertical";

    private static void ApplyGeometryBatch(
        IReadOnlyDictionary<string, object?> sanitizedChanges,
        bool isDiff,
        bool isProtocol,
        Adjustments settings,
        List<string> applied)
    {
        var hasGeometry = false;
        foreach (var k in sanitizedChanges.Keys)
        {
            if (IsGeometryField(k)) { hasGeometry = true; break; }
        }
        if (!hasGeometry) return;

        var g = settings.Geometry;
        var scale = isProtocol ? 1.0 : 0.01;
        double cx = g.CropX, cy = g.CropY, cw = g.CropWidth, ch = g.CropHeight;
        double straighten = g.StraightenDegrees, perspH = g.PerspectiveHorizontal, perspV = g.PerspectiveVertical;
        int turns = g.QuarterTurns;
        bool flipH = g.FlipHorizontal, flipV = g.FlipVertical;

        if (sanitizedChanges.TryGetValue("geometry.straighten_degrees", out var sRaw) && TryGetFiniteDouble(sRaw, out var sVal))
        {
            straighten = Math.Clamp((isDiff ? straighten : 0.0) + sVal, -45.0, 45.0);
            applied.Add("geometry.straighten_degrees");
        }
        if (sanitizedChanges.TryGetValue("geometry.perspective.horizontal", out var phRaw) && TryGetFiniteDouble(phRaw, out var phVal))
        {
            perspH = Math.Clamp((isDiff ? perspH : 0.0) + phVal * scale, -1.0, 1.0);
            applied.Add("geometry.perspective.horizontal");
        }
        if (sanitizedChanges.TryGetValue("geometry.perspective.vertical", out var pvRaw) && TryGetFiniteDouble(pvRaw, out var pvVal))
        {
            perspV = Math.Clamp((isDiff ? perspV : 0.0) + pvVal * scale, -1.0, 1.0);
            applied.Add("geometry.perspective.vertical");
        }
        if (sanitizedChanges.TryGetValue("geometry.quarter_turns", out var qtRaw) && TryGetFiniteDouble(qtRaw, out var qtVal))
        {
            var rawTurns = (int)Math.Round((isDiff ? turns : 0.0) + qtVal);
            turns = ((rawTurns % 4) + 4) % 4;
            applied.Add("geometry.quarter_turns");
        }
        if (sanitizedChanges.TryGetValue("geometry.flip_horizontal", out var fhRaw) && TryGetBool(fhRaw, out var fhVal))
        {
            flipH = fhVal;
            applied.Add("geometry.flip_horizontal");
        }
        if (sanitizedChanges.TryGetValue("geometry.flip_vertical", out var fvRaw) && TryGetBool(fvRaw, out var fvVal))
        {
            flipV = fvVal;
            applied.Add("geometry.flip_vertical");
        }
        if (sanitizedChanges.TryGetValue("geometry.crop.x", out var cxRaw) && TryGetFiniteDouble(cxRaw, out var cxVal))
        {
            cx = Math.Clamp((isDiff ? cx : 0.0) + cxVal * scale, 0.0, 0.999);
            applied.Add("geometry.crop.x");
        }
        if (sanitizedChanges.TryGetValue("geometry.crop.y", out var cyRaw) && TryGetFiniteDouble(cyRaw, out var cyVal))
        {
            cy = Math.Clamp((isDiff ? cy : 0.0) + cyVal * scale, 0.0, 0.999);
            applied.Add("geometry.crop.y");
        }
        if (sanitizedChanges.TryGetValue("geometry.crop.width", out var cwRaw) && TryGetFiniteDouble(cwRaw, out var cwVal))
        {
            cw = Math.Clamp((isDiff ? cw : 0.0) + cwVal * scale, 0.001, 1.0);
            applied.Add("geometry.crop.width");
        }
        if (sanitizedChanges.TryGetValue("geometry.crop.height", out var chRaw) && TryGetFiniteDouble(chRaw, out var chVal))
        {
            ch = Math.Clamp((isDiff ? ch : 0.0) + chVal * scale, 0.001, 1.0);
            applied.Add("geometry.crop.height");
        }
        cw = Math.Min(cw, Math.Max(0.001, 1.0 - cx));
        ch = Math.Min(ch, Math.Max(0.001, 1.0 - cy));
        if (cx + cw > 1.0) cx = Math.Max(0.0, 1.0 - cw);
        if (cy + ch > 1.0) cy = Math.Max(0.0, 1.0 - ch);

        settings.Geometry = g with
        {
            CropX = cx, CropY = cy, CropWidth = cw, CropHeight = ch,
            QuarterTurns = turns, FlipHorizontal = flipH, FlipVertical = flipV,
            StraightenDegrees = straighten, PerspectiveHorizontal = perspH, PerspectiveVertical = perspV
        };
    }

    private static bool IsAdvancedEnumOrObjectField(string key) =>
        key is "effects.grain.tone_curve" or "effects.grain.format_preset"
            or "light.curve" or "light.curve.parametric"
            or "color.grading.shadows" or "color.grading.midtones" or "color.grading.highlights" or "color.grading.global"
            or "color.point_color" or "color.selective_color" or "color.bw.mixer";

    private static bool TrySanitizeAdvancedObjectField(string key, object? rawVal, out object? sanitized, out bool clamped)
    {
        sanitized = null;
        clamped = false;
        if (rawVal == null) return false;

        switch (key)
        {
            case "effects.grain.tone_curve":
            {
                var tcStr = rawVal is JsonElement je && je.ValueKind == JsonValueKind.String ? je.GetString() : rawVal as string;
                if (tcStr is not ("legacy" or "negative_asymmetric")) return false;
                sanitized = tcStr;
                return true;
            }
            case "effects.grain.format_preset":
            {
                var fpStr = rawVal is JsonElement je && je.ValueKind == JsonValueKind.String ? je.GetString() : rawVal as string;
                if (fpStr is not ("custom" or "135" or "120")) return false;
                sanitized = fpStr;
                return true;
            }
            case "color.grading.shadows":
            case "color.grading.midtones":
            case "color.grading.highlights":
            case "color.grading.global":
                if (!TryParseGradingWheel(rawVal, out var wheel, out clamped)) return false;
                sanitized = WheelToDict(wheel);
                return true;
            case "light.curve":
                if (!TryParseToneCurve(rawVal, out var curve)) return false;
                sanitized = JsonSerializer.SerializeToElement(curve);
                return true;
            case "light.curve.parametric":
                if (!TryParseParametricCurve(rawVal, out var param, out clamped)) return false;
                sanitized = ParametricToDict(param);
                return true;
            case "color.point_color":
                if (!TryParsePointColor(rawVal, out var pc, out clamped)) return false;
                sanitized = JsonSerializer.SerializeToElement(pc);
                return true;
            case "color.selective_color":
                if (!TryParseSelectiveColor(rawVal, out var sc, out clamped)) return false;
                sanitized = JsonSerializer.SerializeToElement(sc);
                return true;
            case "color.bw.mixer":
                if (!TryParseBwMixerWeights(rawVal, out var weights, out clamped)) return false;
                sanitized = weights.AsMap().ToDictionary(k => k.Key, v => (object?)v.Value, StringComparer.Ordinal);
                return true;
            default:
                return false;
        }
    }

    private static bool TryApplyAdvancedScalarField(string key, double value, bool isDiff, Adjustments settings)
    {
        double Next(double cur, double lo, double hi) => Math.Clamp((isDiff ? cur : 0.0) + value, lo, hi);

        switch (key)
        {
            case "color.grading.blending":
                settings.ColorGrading = settings.ColorGrading with { Blending = Next(settings.ColorGrading.Blending, 0, 100) };
                return true;
            case "color.grading.balance":
                settings.ColorGrading = settings.ColorGrading with { Balance = Next(settings.ColorGrading.Balance, -100, 100) };
                return true;
            case "color.calibration.shadow_tint":
                settings.Calibration = settings.Calibration with { ShadowTint = Next(settings.Calibration.ShadowTint, -100, 100) };
                return true;
            case "color.calibration.red_hue":
                settings.Calibration = settings.Calibration with { RedHue = Next(settings.Calibration.RedHue, -100, 100) };
                return true;
            case "color.calibration.red_saturation":
                settings.Calibration = settings.Calibration with { RedSaturation = Next(settings.Calibration.RedSaturation, -100, 100) };
                return true;
            case "color.calibration.green_hue":
                settings.Calibration = settings.Calibration with { GreenHue = Next(settings.Calibration.GreenHue, -100, 100) };
                return true;
            case "color.calibration.green_saturation":
                settings.Calibration = settings.Calibration with { GreenSaturation = Next(settings.Calibration.GreenSaturation, -100, 100) };
                return true;
            case "color.calibration.blue_hue":
                settings.Calibration = settings.Calibration with { BlueHue = Next(settings.Calibration.BlueHue, -100, 100) };
                return true;
            case "color.calibration.blue_saturation":
                settings.Calibration = settings.Calibration with { BlueSaturation = Next(settings.Calibration.BlueSaturation, -100, 100) };
                return true;
            case "geometry.lens.defringe_purple_amount":
                settings.Lens = settings.Lens with { DefringePurpleAmount = Next(settings.Lens.DefringePurpleAmount, 0, 20) };
                return true;
            case "geometry.lens.defringe_purple_hue":
                settings.Lens = settings.Lens with { DefringePurpleHue = Next(settings.Lens.DefringePurpleHue, 0, 100) };
                return true;
            case "geometry.lens.defringe_green_amount":
                settings.Lens = settings.Lens with { DefringeGreenAmount = Next(settings.Lens.DefringeGreenAmount, 0, 20) };
                return true;
            case "geometry.lens.defringe_green_hue":
                settings.Lens = settings.Lens with { DefringeGreenHue = Next(settings.Lens.DefringeGreenHue, 0, 100) };
                return true;
            default:
                return false;
        }
    }

    private static bool TryApplyAdvancedNonScalarField(string key, object? value, Adjustments settings)
    {
        switch (key)
        {
            case "effects.grain.tone_curve" when value is string tcStr && tcStr is "legacy" or "negative_asymmetric":
                settings.EditingEffects = settings.EditingEffects with { GrainToneCurve = GrainToneCurveExtensions.ParseGrainToneCurve(tcStr) };
                return true;
            case "effects.grain.format_preset" when value is string fpStr && fpStr is "custom" or "135" or "120":
                settings.EditingEffects = settings.EditingEffects with { GrainFormatPreset = GrainFormatPresetExtensions.ParseGrainFormatPreset(fpStr) };
                return true;
            case "color.grading.shadows" when TryParseGradingWheel(value, out var sh, out _):
                settings.ColorGrading = settings.ColorGrading with { Shadows = sh };
                return true;
            case "color.grading.midtones" when TryParseGradingWheel(value, out var md, out _):
                settings.ColorGrading = settings.ColorGrading with { Midtones = md };
                return true;
            case "color.grading.highlights" when TryParseGradingWheel(value, out var hi, out _):
                settings.ColorGrading = settings.ColorGrading with { Highlights = hi };
                return true;
            case "color.grading.global" when TryParseGradingWheel(value, out var gl, out _):
                settings.ColorGrading = settings.ColorGrading with { Global = gl };
                return true;
            case "light.curve" when TryParseToneCurve(value, out var curve):
                settings.Curve = curve;
                if (curve.Mode == ToneCurveMode.Custom)
                    settings.Set(Parameter.ToneCurve, 0.0);
                return true;
            case "light.curve.apply_to_luminosity" when TryGetBool(value, out var lumCurve):
                settings.Curve = new ToneCurveSettings(settings.Curve.Mode, settings.Curve.Points, settings.Curve.Channels, lumCurve, settings.Curve.Parametric);
                return true;
            case "light.curve.parametric" when TryParseParametricCurve(value, out var param, out _):
                settings.Curve = new ToneCurveSettings(settings.Curve.Mode, settings.Curve.Points, settings.Curve.Channels, settings.Curve.ApplyToLuminosity, param);
                return true;
            case "color.point_color" when TryParsePointColor(value, out var pc, out _):
                settings.PointColor = pc;
                return true;
            case "color.selective_color" when TryParseSelectiveColor(value, out var sc, out _):
                settings.SelectiveColor = sc;
                return true;
            case "color.bw.enabled" when TryGetBool(value, out var bwOn):
                settings.BwMixer = settings.BwMixer with { Enabled = bwOn };
                return true;
            case "color.bw.mixer" when TryParseBwMixerWeights(value, out var weights, out _):
                settings.BwMixer = settings.BwMixer with { Mixer = weights };
                return true;
            default:
                return false;
        }
    }

    private static bool TryParseFlexibleLocalMaskStack(object? raw, out LocalMaskStackSettings stack)
    {
        stack = new LocalMaskStackSettings();
        if (raw == null) return true;
        try
        {
            var json = ToJsonElement(raw);
            if (json.ValueKind == JsonValueKind.Null) return true;
            if (TryParseStrictMasks(json.ValueKind == JsonValueKind.Array ? WrapLayers(json) : json) is { } strict)
            {
                stack = strict;
                return true;
            }

            var layerArray = json.ValueKind == JsonValueKind.Array
                ? json
                : json.ValueKind == JsonValueKind.Object && json.TryGetProperty("layers", out var lEl) && lEl.ValueKind == JsonValueKind.Array
                    ? lEl
                    : json.ValueKind == JsonValueKind.Object && json.TryGetProperty("masks", out var mEl) && mEl.ValueKind == JsonValueKind.Array
                        ? mEl
                        : default;
            if (layerArray.ValueKind != JsonValueKind.Array) return false;

            var layers = new List<LocalMaskLayer>();
            var idx = 0;
            foreach (var item in layerArray.EnumerateArray())
            {
                if (item.ValueKind != JsonValueKind.Object || layers.Count >= LocalMaskLimits.MaxLayers) continue;
                idx++;
                // 状态里原样送回的图层按正式格式读；简写格式会换算单位、丢掉画笔和曲线。
                if (item.TryGetProperty("components", out _) && TryParseStrictMasks(WrapLayers(new[] { item })) is { } listed)
                {
                    layers.Add(listed.Layers[0]);
                    continue;
                }
                var layerId = ReadString(item, "id") ?? $"mask-{idx}";
                var name = ReadString(item, "name") ?? $"Mask {idx}";
                var enabled = ReadBool(item, "enabled", defaultValue: true);
                var inverted = ReadBool(item, "inverted", defaultValue: false);
                var amount = Math.Clamp(ReadNumber(item, "amount", 100.0), 0.0, 100.0);

                var components = ParseShorthandComponents(item, layerId);
                var adjEl = item.TryGetProperty("adjustments", out var adjNode) && adjNode.ValueKind == JsonValueKind.Object ? adjNode : item;
                var adjs = ParseShorthandMaskAdjustments(adjEl);
                layers.Add(new LocalMaskLayer(layerId, name, enabled, inverted, amount, components, adjs));
            }
            stack = new LocalMaskStackSettings(layers);
            // 超出数量上限的图层和组件会被跳过；其中有图像蒙版时整项拒绝，不能悄悄丢掉。
            var sent = layerArray.EnumerateArray().Where(l => l.ValueKind == JsonValueKind.Object).SelectMany(l =>
                l.TryGetProperty("components", out var c) && c.ValueKind == JsonValueKind.Array ? c.EnumerateArray().ToArray() : [l]);
            return stack.IsValid && stack.Layers.Sum(l => l.Components.Count(c => c.Raster != null)) ==
                sent.Count(c => c.ValueKind == JsonValueKind.Object && (ReadString(c, "kind") ?? InferShorthandKind(c)) == "raster");
        }
        catch
        {
            return false;
        }
    }

    private static JsonElement WrapLayers(object layers) => JsonSerializer.SerializeToElement(new { layers });

    private static LocalMaskStackSettings? TryParseStrictMasks(JsonElement json)
    {
        try { return json.Deserialize<LocalMaskStackSettings>() is { IsValid: true } parsed ? parsed : null; }
        catch { return null; }
    }

    private static List<LocalMaskComponent> ParseShorthandComponents(JsonElement layerEl, string layerId)
    {
        var comps = new List<LocalMaskComponent>();
        if (layerEl.TryGetProperty("components", out var compArr) && compArr.ValueKind == JsonValueKind.Array)
        {
            var cIdx = 0;
            foreach (var cEl in compArr.EnumerateArray())
            {
                if (cEl.ValueKind != JsonValueKind.Object || comps.Count >= LocalMaskLimits.MaxComponentsPerLayer) continue;
                cIdx++;
                comps.Add(BuildShorthandComponent(cEl, $"{layerId}-c{cIdx}"));
            }
            // 明确写成空列表表示删掉全部组件。
            var self = JsonObject.Create(layerEl)!;
            if (comps.Count > 0 || !(NamesShape(self) || IsRaster(self))) return comps;
        }
        comps.Add(BuildShorthandComponent(layerEl, $"{layerId}-c1"));
        return comps;
    }

    private static LocalMaskComponent BuildShorthandComponent(JsonElement el, string fallbackId)
    {
        var id = ReadString(el, "id") ?? fallbackId;
        var op = ReadString(el, "op") switch
        {
            "subtract" => LocalMaskOp.Subtract,
            "intersect" => LocalMaskOp.Intersect,
            _ => LocalMaskOp.Add
        };
        var enabled = ReadBool(el, "enabled", defaultValue: true);
        var inverted = ReadBool(el, "inverted", defaultValue: false);
        var opacity = Math.Clamp(ReadNumber(el, "opacity", 100.0), 0.0, 100.0);
        var kind = ReadString(el, "kind") ?? InferShorthandKind(el);

        switch (kind)
        {
            case "linear":
            case "linear_gradient":
            {
                var lEl = el.TryGetProperty("linear", out var nested) && nested.ValueKind == JsonValueKind.Object ? nested : el;
                var start = ReadPoint(lEl, "start", new LocalMaskPoint(ReadNumber(lEl, "start_x", 0.25), ReadNumber(lEl, "start_y", 0.5)));
                var end = ReadPoint(lEl, "end", new LocalMaskPoint(ReadNumber(lEl, "end_x", 0.75), ReadNumber(lEl, "end_y", 0.5)));
                var feather = Math.Clamp(ReadNumber(lEl, "feather", 50.0), 0.0, 100.0);
                return new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id, op, enabled, inverted, opacity,
                    linear: new LocalMaskLinearParams(start, end, feather));
            }
            case "luminance_range":
            {
                var lr = el.TryGetProperty("luminance_range", out var nested) && nested.ValueKind == JsonValueKind.Object ? nested : el;
                var low = Math.Clamp(ReadNumber(lr, "low", 0.0), 0.0, 1.0);
                var high = Math.Clamp(ReadNumber(lr, "high", 1.0), low, 1.0);
                var lf = Math.Clamp(ReadNumber(lr, "low_feather", 0.1), 0.0, 1.0);
                var hf = Math.Clamp(ReadNumber(lr, "high_feather", 0.1), 0.0, 1.0);
                return new LocalMaskComponent(LocalMaskComponentKind.LuminanceRange, id, op, enabled, inverted, opacity,
                    luminanceRange: new LocalMaskLuminanceRangeParams(low, high, lf, hf));
            }
            case "color_range":
            {
                var cr = el.TryGetProperty("color_range", out var nested) && nested.ValueKind == JsonValueKind.Object ? nested : el;
                var hue = WrapHue(ReadNumber(cr, "src_hue", ReadNumber(cr, "srcHue", 0.0)));
                var sat = Math.Clamp(ReadNumber(cr, "src_saturation", ReadNumber(cr, "srcSaturation", 0.5)), 0.0, 1.0);
                var lum = Math.Clamp(ReadNumber(cr, "src_luminance", ReadNumber(cr, "srcLuminance", 0.5)), 0.0, 1.0);
                var range = Math.Clamp(ReadNumber(cr, "range", 50.0), 0.0, 100.0);
                var hr = Math.Clamp(ReadNumber(cr, "hue_range", ReadNumber(cr, "hueRange", 50.0)), 0.0, 100.0);
                var sr = Math.Clamp(ReadNumber(cr, "sat_range", ReadNumber(cr, "satRange", 50.0)), 0.0, 100.0);
                var lr = Math.Clamp(ReadNumber(cr, "lum_range", ReadNumber(cr, "lumRange", 50.0)), 0.0, 100.0);
                return new LocalMaskComponent(LocalMaskComponentKind.ColorRange, id, op, enabled, inverted, opacity,
                    colorRange: new LocalMaskColorRangeParams(hue, sat, lum, range, hr, sr, lr));
            }
            case "low_sat_protect":
            {
                var ls = el.TryGetProperty("low_sat_protect", out var nested) && nested.ValueKind == JsonValueKind.Object ? nested : el;
                var threshold = Math.Clamp(ReadNumber(ls, "threshold", 0.35), 0.0, 1.0);
                var feather = Math.Clamp(ReadNumber(ls, "feather", 0.25), 0.0, 1.0);
                var strength = Math.Clamp(ReadNumber(ls, "strength", 100.0), 0.0, 100.0);
                return new LocalMaskComponent(LocalMaskComponentKind.LowSatProtect, id, op, enabled, inverted, opacity,
                    lowSatProtect: new LocalMaskLowSatProtectParams(threshold, feather, strength));
            }
            // 缺少数据的栅格组件必须整体拒绝；落入下面的默认分支会把它悄悄换成径向渐变。
            case "raster":
                return new LocalMaskComponent(LocalMaskComponentKind.Raster, id, op, enabled, inverted, opacity,
                    raster: LocalMaskRasterParams.ReadJson(LocalMaskValidation.ReadRequiredObject(el, "raster")));
            default:
            {
                var rEl = el.TryGetProperty("radial", out var nested) && nested.ValueKind == JsonValueKind.Object ? nested : el;
                var center = ReadPoint(rEl, "center", new LocalMaskPoint(ReadNumber(rEl, "center_x", 0.5), ReadNumber(rEl, "center_y", 0.5)));
                var rx = Math.Clamp(ReadNumber(rEl, "radius_x", 0.25), 0.01, 2.0);
                var ry = Math.Clamp(ReadNumber(rEl, "radius_y", 0.25), 0.01, 2.0);
                var rot = Math.Clamp(ReadNumber(rEl, "rotation_deg", 0.0), -180.0, 180.0);
                var feather = Math.Clamp(ReadNumber(rEl, "feather", 50.0), 0.0, 100.0);
                var mid = Math.Clamp(ReadNumber(rEl, "midpoint", 50.0), 0.0, 100.0);
                return new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, id, op, enabled, inverted, opacity,
                    radial: new LocalMaskRadialParams(center, rx, ry, rot, feather, mid));
            }
        }
    }

    private static LocalMaskAdjustments ParseShorthandMaskAdjustments(JsonElement adjEl)
    {
        double ReadAdj(string k, double min, double max, string? alt = null)
        {
            var raw = ReadNumber(adjEl, k, double.NaN);
            if (!double.IsFinite(raw) && alt != null) raw = ReadNumber(adjEl, alt, double.NaN);
            return double.IsFinite(raw) ? Math.Clamp(raw, min, max) : 0.0;
        }
        var exp = ReadAdj("exposure_ev", -4, 4, "light.exposure");
        if (exp == 0) exp = ReadAdj("exposure", -4, 4);
        return new LocalMaskAdjustments(
            ExposureEv: exp,
            Contrast: ReadAdj("contrast", -100, 100, "light.contrast") / 100.0,
            Highlights: -ReadAdj("highlights", -100, 100, "light.highlights") / 100.0,
            Shadows: ReadAdj("shadows", -100, 100, "light.shadows") / 100.0,
            BlackPoint: ReadAdj("black_point", -100, 100, "tone.black_point") / 100.0,
            WhitePoint: ReadAdj("white_point", -100, 100, "tone.white_point") / 100.0,
            Temperature: ReadAdj("temperature", -100, 100),
            Tint: ReadAdj("tint", -100, 100),
            Saturation: ReadAdj("saturation", -100, 100, "color.saturation") / 100.0,
            HueShift: ReadAdj("hue_shift", -180, 180),
            Texture: ReadAdj("texture", -100, 100, "effects.texture") / 100.0,
            Clarity: ReadAdj("clarity", -100, 100, "effects.clarity") / 100.0,
            Dehaze: ReadAdj("dehaze", -100, 100, "effects.dehaze") / 100.0,
            Sharpening: ReadAdj("sharpening", -100, 100, "detail.sharpening") / 100.0,
            Denoise: ReadAdj("denoise", 0, 100) / 100.0);
    }

    private static string InferShorthandKind(JsonElement el)
    {
        if (el.TryGetProperty("luminance_range", out _)) return "luminance_range";
        if (el.TryGetProperty("color_range", out _)) return "color_range";
        if (el.TryGetProperty("low_sat_protect", out _)) return "low_sat_protect";
        if (el.TryGetProperty("linear", out _)) return "linear_gradient";
        if (el.TryGetProperty("raster", out _)) return "raster";
        return "radial_gradient";
    }

    private static bool TryParseGradingWheel(object? raw, out ColorGradingWheel wheel, out bool clamped)
    {
        wheel = new();
        clamped = false;
        if (raw == null) return false;
        var el = ToJsonElement(raw);
        if (el.ValueKind != JsonValueKind.Object) return false;
        var rawH = ReadNumber(el, "hue", 0.0);
        var rawS = ReadNumber(el, "saturation", 0.0);
        var rawL = ReadNumber(el, "luminance", 0.0);
        var h = WrapHue(rawH);
        var s = Math.Clamp(rawS, 0.0, 100.0);
        var l = Math.Clamp(rawL, -100.0, 100.0);
        clamped = (h != rawH && rawH != 360.0) || s != rawS || l != rawL;
        wheel = new ColorGradingWheel(h, s, l);
        return wheel.IsValid;
    }

    private static bool TryParseToneCurve(object? raw, out ToneCurveSettings curve)
    {
        curve = new();
        if (raw == null) return false;
        try
        {
            var el = ToJsonElement(raw);
            if (el.ValueKind != JsonValueKind.Object) return false;
            curve = ToneCurveSettings.Parse(el, allowV2Fields: true);
            return true;
        }
        catch { return false; }
    }

    private static bool TryParseParametricCurve(object? raw, out ToneCurveParametric parametric, out bool clamped)
    {
        parametric = new();
        clamped = false;
        if (raw == null) return false;
        var el = ToJsonElement(raw);
        if (el.ValueKind != JsonValueKind.Object) return false;
        double ClampTrack(string k, double def, double lo, double hi, ref bool didClamp)
        {
            var v = ReadNumber(el, k, def);
            var c = Math.Clamp(v, lo, hi);
            if (Math.Abs(c - v) > 1e-9) didClamp = true;
            return c;
        }
        var did = false;
        var hi = ClampTrack("highlights", 0.0, -100.0, 100.0, ref did);
        var li = ClampTrack("lights", 0.0, -100.0, 100.0, ref did);
        var dk = ClampTrack("darks", 0.0, -100.0, 100.0, ref did);
        var sh = ClampTrack("shadows", 0.0, -100.0, 100.0, ref did);
        var sSh = ClampTrack("split_shadow", 0.25, 0.05, 0.45, ref did);
        var sMid = ClampTrack("split_midtone", 0.50, 0.25, 0.75, ref did);
        var sHi = ClampTrack("split_highlight", 0.75, 0.55, 0.95, ref did);
        sMid = Math.Min(0.75, Math.Max(sSh + 0.02, sMid));
        sHi = Math.Min(0.95, Math.Max(sMid + 0.02, sHi));
        parametric = new ToneCurveParametric(hi, li, dk, sh, sSh, sMid, sHi);
        clamped = did;
        return parametric.IsValid;
    }

    private static bool TryParsePointColor(object? raw, out PointColorSettings pointColor, out bool clamped)
    {
        pointColor = new();
        clamped = false;
        if (raw == null) return false;
        var el = ToJsonElement(raw);
        if (el.ValueKind != JsonValueKind.Object || !el.TryGetProperty("swatches", out var arr) || arr.ValueKind != JsonValueKind.Array)
            return false;
        var swatches = new List<PointColorSwatch>();
        foreach (var sw in arr.EnumerateArray())
        {
            if (sw.ValueKind != JsonValueKind.Object || swatches.Count >= AdjustmentFieldSpec.SubFields.PointColor.MaxSwatches)
                continue;
            var sh = ReadNumber(sw, "src_hue", ReadNumber(sw, "srcHue", double.NaN));
            var ss = ReadNumber(sw, "src_saturation", ReadNumber(sw, "srcSaturation", double.NaN));
            var sl = ReadNumber(sw, "src_luminance", ReadNumber(sw, "srcLuminance", double.NaN));
            if (!double.IsFinite(sh) || !double.IsFinite(ss) || !double.IsFinite(sl)) continue;
            swatches.Add(new PointColorSwatch(
                SrcHue: WrapHue(sh),
                SrcSaturation: Math.Clamp(ss, 0.0, 1.0),
                SrcLuminance: Math.Clamp(sl, 0.0, 1.0),
                HueShift: Math.Clamp(ReadNumber(sw, "hue_shift", ReadNumber(sw, "hueShift", 0.0)), -100.0, 100.0),
                SaturationShift: Math.Clamp(ReadNumber(sw, "saturation_shift", ReadNumber(sw, "saturationShift", 0.0)), -100.0, 100.0),
                LuminanceShift: Math.Clamp(ReadNumber(sw, "luminance_shift", ReadNumber(sw, "luminanceShift", 0.0)), -100.0, 100.0),
                Range: Math.Clamp(ReadNumber(sw, "range", 50.0), 0.0, 100.0),
                HueRange: Math.Clamp(ReadNumber(sw, "hue_range", ReadNumber(sw, "hueRange", 50.0)), 0.0, 100.0),
                SatRange: Math.Clamp(ReadNumber(sw, "sat_range", ReadNumber(sw, "satRange", 50.0)), 0.0, 100.0),
                LumRange: Math.Clamp(ReadNumber(sw, "lum_range", ReadNumber(sw, "lumRange", 50.0)), 0.0, 100.0),
                Variance: Math.Clamp(ReadNumber(sw, "variance", 0.0), -100.0, 100.0),
                Enabled: ReadBool(sw, "enabled", defaultValue: true)));
        }
        pointColor = new PointColorSettings(swatches);
        return true;
    }

    private static bool TryParseSelectiveColor(object? raw, out SelectiveColorSettings selective, out bool clamped)
    {
        selective = new();
        clamped = false;
        if (raw == null) return false;
        var el = ToJsonElement(raw);
        if (el.ValueKind != JsonValueKind.Object) return false;
        var method = ReadString(el, "method") == "absolute" ? SelectiveColorMethod.Absolute : SelectiveColorMethod.Relative;
        var bRoot = el.TryGetProperty("bands", out var bObj) && bObj.ValueKind == JsonValueKind.Object ? bObj : el;
        SelectiveColorBand ReadBand(string name)
        {
            if (!bRoot.TryGetProperty(name, out var b) || b.ValueKind != JsonValueKind.Object) return new();
            return new SelectiveColorBand(
                Cyan: Math.Clamp(ReadNumber(b, "cyan", 0.0), -100.0, 100.0),
                Magenta: Math.Clamp(ReadNumber(b, "magenta", 0.0), -100.0, 100.0),
                Yellow: Math.Clamp(ReadNumber(b, "yellow", 0.0), -100.0, 100.0),
                Black: Math.Clamp(ReadNumber(b, "black", 0.0), -100.0, 100.0));
        }
        selective = new SelectiveColorSettings(method, new SelectiveColorBands
        {
            Reds = ReadBand("reds"), Yellows = ReadBand("yellows"), Greens = ReadBand("greens"),
            Cyans = ReadBand("cyans"), Blues = ReadBand("blues"), Magentas = ReadBand("magentas"),
            Whites = ReadBand("whites"), Neutrals = ReadBand("neutrals"), Blacks = ReadBand("blacks")
        });
        return true;
    }

    private static bool TryParseBwMixerWeights(object? raw, out BwMixerWeights weights, out bool clamped)
    {
        weights = new();
        clamped = false;
        if (raw == null) return false;
        var el = ToJsonElement(raw);
        if (el.ValueKind != JsonValueKind.Object) return false;
        var did = false;
        double Ch(string k)
        {
            var v = ReadNumber(el, k, 0.0);
            var c = Math.Clamp(v, -100.0, 100.0);
            if (Math.Abs(c - v) > 1e-9) did = true;
            return c;
        }
        weights = new BwMixerWeights(
            Red: Ch("red"), Orange: Ch("orange"), Yellow: Ch("yellow"), Green: Ch("green"),
            Aqua: Ch("aqua"), Blue: Ch("blue"), Purple: Ch("purple"), Magenta: Ch("magenta"));
        clamped = did;
        return true;
    }

    private static Dictionary<string, object?> WheelToDict(ColorGradingWheel w) => new(StringComparer.Ordinal)
    {
        ["hue"] = Math.Round(w.Hue, 2),
        ["saturation"] = Math.Round(w.Saturation, 2),
        ["luminance"] = Math.Round(w.Luminance, 2)
    };

    private static Dictionary<string, object?> ParametricToDict(ToneCurveParametric p) => new(StringComparer.Ordinal)
    {
        ["highlights"] = Math.Round(p.Highlights, 2),
        ["lights"] = Math.Round(p.Lights, 2),
        ["darks"] = Math.Round(p.Darks, 2),
        ["shadows"] = Math.Round(p.Shadows, 2),
        ["split_shadow"] = Math.Round(p.SplitShadow, 4),
        ["split_midtone"] = Math.Round(p.SplitMidtone, 4),
        ["split_highlight"] = Math.Round(p.SplitHighlight, 4)
    };

    private static JsonElement ToJsonElement(object raw) =>
        raw is JsonElement je ? je : JsonSerializer.SerializeToElement(raw);

    private static double ReadNumber(JsonElement obj, string prop, double fallback) =>
        obj.TryGetProperty(prop, out var el) && el.ValueKind == JsonValueKind.Number &&
        el.TryGetDouble(out var v) && double.IsFinite(v)
            ? v
            : fallback;

    private static string? ReadString(JsonElement obj, string prop) =>
        obj.TryGetProperty(prop, out var el) && el.ValueKind == JsonValueKind.String ? el.GetString() : null;

    private static bool ReadBool(JsonElement obj, string prop, bool defaultValue) =>
        obj.TryGetProperty(prop, out var el) && el.ValueKind is JsonValueKind.True or JsonValueKind.False
            ? el.GetBoolean()
            : defaultValue;

    private static LocalMaskPoint ReadPoint(JsonElement obj, string prop, LocalMaskPoint fallback)
    {
        if (!obj.TryGetProperty(prop, out var p) || p.ValueKind != JsonValueKind.Object) return fallback;
        return new LocalMaskPoint(
            Math.Clamp(ReadNumber(p, "x", fallback.X), -2.0, 3.0),
            Math.Clamp(ReadNumber(p, "y", fallback.Y), -2.0, 3.0));
    }

    private static double WrapHue(double raw)
    {
        if (!double.IsFinite(raw)) return 0.0;
        var mod = raw % 360.0;
        var norm = mod < 0.0 ? mod + 360.0 : mod;
        return norm >= 360.0 ? 0.0 : norm;
    }
}
