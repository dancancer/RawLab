using System.Text.Json;
using F = RawLab.Windows.AdjustmentField;
using static RawLab.Windows.AdjustmentPayload;

namespace RawLab.Windows;

internal static class HDRAdjustmentTransfer
{
    private static readonly F[] Scalars = [F.Exposure, F.Contrast, F.Highlights, F.Shadows, F.Saturation, F.HdrTemperature, F.HdrTint];

    internal static AdjustmentPayload Capture(AdjustmentScope scope, SavedEdit edit, AdjustmentTransferContext context)
    {
        var settings = edit.Settings.HDR;
        if (settings is not { Mode: HDRMode.Hdr } || !settings.IsValid)
            throw new AdjustmentTransferException(AdjustmentFailure.InvalidPayload, "hdr.settings");
        if (scope.IncludeMasks || scope.IncludeHeal || scope.IncludeCaptureSharpening)
            throw new AdjustmentTransferException(
                AdjustmentFailure.Incompatible,
                scope.IncludeMasks ? "local_masks" : (scope.IncludeHeal ? "spot_heal" : "capture_sharpening"));
        var values = Values(settings);
        var neutral = Values(new HDRSettings());
        var allowed = AdjustmentFields.HDRTransferFields(context.SupportsHDRCameraDevelopment);
        var all = AdjustmentFields.HDRSupportedFor(settings.ProcessingVersion);
        if (context.SupportsHDRCameraDevelopment) {
            values[F.HdrCameraDevelopment] = CameraValue(settings.CameraSettings);
            neutral[F.HdrCameraDevelopment] = CameraValue(new());
            if (!Same(values[F.HdrCameraDevelopment],neutral[F.HdrCameraDevelopment])) all = all.Append(F.HdrCameraDevelopment).ToHashSet();
        }
        var fields = scope.Kind switch {
            "all" => all,
            "modified" => allowed.Except(AdjustmentFields.HDRGeometry)
                .Where(field => !Same(values[field], neutral[field])).ToHashSet(),
            "custom" => CustomFields(scope.Fields,allowed),
            _ => throw new AdjustmentTransferException(AdjustmentFailure.InvalidPayload, "scope")
        };
        if (fields.Count == 0) throw new AdjustmentTransferException(AdjustmentFailure.EmptyScope);
        var requiredVersion = fields.Overlaps(AdjustmentFields.HDRV9ToneExtensions) ||
            fields.Overlaps(AdjustmentFields.HDRV9ColorExtensions) ||
            Enum.GetValues<ColorGradingZone>().Any(z => fields.Contains(z switch {
                ColorGradingZone.Shadows => F.GradingShadows,
                ColorGradingZone.Midtones => F.GradingMidtones,
                _ => F.GradingHighlights
            }) && settings.ColorSettings.Grading[z].Luminance != 0)
            ? 9
            : fields.Contains(F.HdrLook) ? 7 : fields.Overlaps(AdjustmentFields.HDRDetail) ? 6 :
            fields.Overlaps(AdjustmentFields.HDREffects) ? 5 : fields.Overlaps(AdjustmentFields.HDRRendition) ? 4 :
            fields.Overlaps(AdjustmentFields.HDRColor) ? 3 : fields.Overlaps(AdjustmentFields.HDRTone) ? 2 : 1;
        var version = Math.Max(requiredVersion, settings.ProcessingVersion);
        if (Native.IsNativeLibraryAvailable())
        {
            var req = new Dictionary<string, object?>
            {
                ["is_hdr"] = true,
                ["is_raw"] = false,
                ["camera_raw"] = context.SupportsHDRCameraDevelopment,
                ["identifier"] = context.Identifier,
                ["processing_version"] = edit.Settings.Processing.Version,
                ["hdr_processing_version"] = version,
                ["scope"] = "custom",
                ["fields"] = fields.Select(f => f.ID()).ToArray(),
                ["values"] = values.ToDictionary(p => p.Key.ID(), p => p.Value)
            };
            Native.DcpBlob outBlob = default, errBlob = default;
            var st = Native.sony2fuji_transfer_capture_json(JsonSerializer.Serialize(req), ref outBlob, ref errBlob);
            var payloadJson = Native.ConsumeBlobUtf8(ref outBlob);
            if (st != 0)
            {
                var (reason, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
                throw NativeDomainHelpers.MapTransferException(reason, message);
            }
            _ = Native.ConsumeBlobUtf8(ref errBlob);
            return AdjustmentPayload.Parse(payloadJson);
        }
        return new(new(context.Identifier, false, edit.Settings.Processing.Version, null, version),
            values.Where(pair => fields.Contains(pair.Key)).ToDictionary(pair => pair.Key, pair => pair.Value), 2, 2);
    }

    private static IReadOnlySet<F> CustomFields(IReadOnlySet<F>? fields,IReadOnlySet<F> allowed)
    {
        if (fields == null) throw new AdjustmentTransferException(AdjustmentFailure.EmptyScope);
        if (fields.SetEquals(AdjustmentFields.Common)) return AdjustmentFields.HDRCommon;
        if (!fields.IsSubsetOf(allowed))
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "hdr.fields");
        return fields;
    }

    internal static SavedEdit Prepare(AdjustmentPayload payload, SavedEdit target, bool cameraRaw, string? hdrLooksDirectory = null)
    {
        if (target.Settings.HDR is not { } current)
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "hdr.target");
        var canApplyCaptureSharpening = cameraRaw && !PhotoInput.IsX3f(target.Identity.Path) && target.Settings.Processing.SupportsRawFrontEndV4;
        if (payload.CaptureSharpening != null && !canApplyCaptureSharpening && payload.Values.Count == 0)
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "capture_sharpening");
        var hdr = PrepareSettings(payload, current, cameraRaw, hdrLooksDirectory);
        var updatedSettings = target.Settings with
        {
            HDR = hdr,
            HDRCameraAIEnabled = target.Settings.HDRCameraAIEnabled && hdr.CameraSettings.AllowsAI
        };
        if (payload.CaptureSharpening is { } cs && canApplyCaptureSharpening)
            updatedSettings = updatedSettings with { RawDetail = cs.Enabled ? null : false, CaptureSharpening = cs.RequiresSchemaV27 ? cs : null };
        return target with { Settings = updatedSettings };
    }

    internal static AdjustmentPayload CaptureBatchPayload(
        string identifier,
        HDRSettings settings,
        int processingVersion,
        bool targetIsHdr)
    {
        var req = new Dictionary<string, object?>
        {
            ["is_hdr"] = true,
            ["scope"] = "batch",
            ["target_is_hdr"] = targetIsHdr,
            ["identifier"] = identifier,
            ["processing_version"] = processingVersion,
            ["hdr_processing_version"] = settings.ProcessingVersion,
            ["values"] = Values(settings).ToDictionary(p => p.Key.ID(), p => p.Value)
        };
        Native.DcpBlob outBlob = default, errBlob = default;
        var st = Native.sony2fuji_transfer_hdr_capture_json(JsonSerializer.Serialize(req), ref outBlob, ref errBlob);
        var payloadJson = Native.ConsumeBlobUtf8(ref outBlob);
        if (st != 0)
        {
            var (reason, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
            throw NativeDomainHelpers.MapTransferException(reason, message);
        }
        _ = Native.ConsumeBlobUtf8(ref errBlob);
        return AdjustmentPayload.Parse(payloadJson);
    }

    internal static AdjustmentPayload ConvertToLegacyPayload(AdjustmentPayload payload)
    {
        Native.DcpBlob outBlob = default, errBlob = default;
        var st = Native.sony2fuji_transfer_hdr_legacy_payload_json(payload.ToNativeTransferJson(), ref outBlob, ref errBlob);
        var legacyJson = Native.ConsumeBlobUtf8(ref outBlob);
        if (st != 0)
        {
            var (reason, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
            throw NativeDomainHelpers.MapTransferException(reason, message);
        }
        _ = Native.ConsumeBlobUtf8(ref errBlob);
        return AdjustmentPayload.Parse(legacyJson);
    }

    internal static HDRSettings PrepareSettings(AdjustmentPayload payload, HDRSettings current, bool cameraRaw = false, string? hdrLooksDirectory = null)
    {
        payload.Validate();
        if (payload.LocalMasks != null || payload.SpotHeal != null)
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, payload.LocalMasks != null ? "local_masks" : "spot_heal");
        if (current.Mode != HDRMode.Hdr || !current.IsValid)
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "hdr.target");
        if (Native.IsNativeLibraryAvailable() && payload.HasNativeValidatableFields)
        {
            var targetDoc = new Dictionary<string, object?>
            {
                ["kind"] = "hdr",
                ["platform"] = "windows",
                ["hdr_processing_version"] = Math.Max(current.ProcessingVersion, 10),
                ["camera_raw"] = cameraRaw,
                ["values"] = Values(current).ToDictionary(p => p.Key.ID(), p => p.Value)
            };
            Native.DcpBlob outBlob = default, errBlob = default;
            var st = Native.sony2fuji_transfer_hdr_prepare_json(payload.ToNativeTransferJson(), JsonSerializer.Serialize(targetDoc), cameraRaw ? 1 : 0, ref outBlob, ref errBlob);
            _ = Native.ConsumeBlobUtf8(ref outBlob);
            if (st != 0)
            {
                var (reason, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
                throw NativeDomainHelpers.MapTransferException(reason, message);
            }
            _ = Native.ConsumeBlobUtf8(ref errBlob);
        }
        if (!payload.Fields.IsSubsetOf(AdjustmentFields.HDRTransferFields(cameraRaw)))
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "hdr.fields");
        if (!payload.Source.IsHDR && (payload.Fields.Overlaps(AdjustmentFields.HDRTone) || payload.Fields.Overlaps(AdjustmentFields.HDRV9ToneExtensions)))
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "hdr.tone");
        if (!payload.Source.IsHDR && (payload.Fields.Overlaps(AdjustmentFields.HDRColor) || payload.Fields.Overlaps(AdjustmentFields.HDRV9ColorExtensions)))
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "hdr.color");
        if (!payload.Source.IsHDR && payload.Fields.Overlaps(AdjustmentFields.HDREffects))
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "hdr.effects");
        if (!payload.Source.IsHDR && payload.Fields.Overlaps(AdjustmentFields.HDRDetail))
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "hdr.detail");
        var result = current;
        foreach (var field in Scalars)
        {
            if (payload[field] is not { } raw) continue;
            var number = Number(raw) ?? throw new AdjustmentTransferException(AdjustmentFailure.InvalidPayload, field.ID());
            if (payload.Source.Recipe is { } recipe && recipe.Strength != 1 && AdjustmentTransferValues.Scaled.Contains(field) &&
                !(recipe.StacksBase && field is F.Exposure or F.Highlights or F.Shadows))
                number = field is F.Contrast or F.Saturation ? 1 + (number - 1) * recipe.Strength : number * recipe.Strength;
            var value = field switch {
                F.Contrast or F.Saturation => Percent((number - 1) * 100),
                F.Highlights => Percent(-number * 100),
                F.Shadows => Percent(number * 100),
                _ => number
            };
            result = field switch {
                F.Exposure => result with { Exposure = value }, F.Contrast => result with { Contrast = value },
                F.Highlights => result with { Highlights = value }, F.Shadows => result with { Shadows = value },
                F.Saturation => result with { Saturation = value }, F.HdrTemperature => result with { Temperature = value },
                F.HdrTint => result with { Tint = value }, _ => result
            };
        }
        var geometry = result.Geometry;
        geometry = geometry with {
            CropX = Number(payload[F.CropX]) ?? geometry.CropX, CropY = Number(payload[F.CropY]) ?? geometry.CropY,
            CropWidth = Number(payload[F.CropWidth]) ?? geometry.CropWidth, CropHeight = Number(payload[F.CropHeight]) ?? geometry.CropHeight,
            QuarterTurns = (int)(Number(payload[F.QuarterTurns]) ?? geometry.QuarterTurns),
            FlipHorizontal = Boolean(payload[F.FlipHorizontal]) ?? geometry.FlipHorizontal,
            FlipVertical = Boolean(payload[F.FlipVertical]) ?? geometry.FlipVertical,
            StraightenDegrees = Number(payload[F.Straighten]) ?? geometry.StraightenDegrees,
            PerspectiveHorizontal = Number(payload[F.PerspectiveHorizontal]) ?? geometry.PerspectiveHorizontal,
            PerspectiveVertical = Number(payload[F.PerspectiveVertical]) ?? geometry.PerspectiveVertical
        };
        var tone = result.ToneSettings;
        if (Number(payload[F.BlackPoint]) is { } black) tone = tone with { BlackPoint = black };
        if (Number(payload[F.WhitePoint]) is { } white) tone = tone with { WhitePoint = white };
        if (Number(payload[F.SCurve]) is { } strength && strength != tone.CurveStrength / 100)
            tone = tone with { CurveStrength = strength * 100 };
        if (payload[F.Curve] is { } curve) {
            var parsed = ToneCurveSettings.Parse(curve, allowV2Fields: false);
            tone = tone with { Curve = new(parsed.Mode, parsed.Points, parsed.Channels, tone.Curve.ApplyToLuminosity, tone.Curve.Parametric) };
        }
        if (Boolean(payload[F.CurveApplyToLuminosity]) is { } applyLum)
            tone = tone with { Curve = new(tone.Curve.Mode, tone.Curve.Points, tone.Curve.Channels, applyLum, tone.Curve.Parametric) };
        if (payload[F.CurveParametric] is { } paramElem)
            tone = tone with { Curve = new(tone.Curve.Mode, tone.Curve.Points, tone.Curve.Channels, tone.Curve.ApplyToLuminosity, ToneCurveParametric.Parse(paramElem)) };
        var color = result.ColorSettings;
        if (Number(payload[F.Vibrance]) is { } vibrance) color = color with { Vibrance = vibrance };
        foreach (var field in payload.Fields)
        {
            if (field.HslIndex() is { } index && Number(payload[field]) is { } amount)
                color = color with { Hsl = color.Hsl.WithValue(index / 8, index % 8, amount) };
            if (field.GradingZone() is { } zone && payload[field] is { } wheel)
                color = color with { Grading = color.Grading.With(zone, AdjustmentTransferValues.ParseWheel(wheel)) };
        }
        if (payload[F.GradingGlobal] is { } globalElem)
            color = color with { Grading = color.Grading with { Global = AdjustmentTransferValues.ParseWheel(globalElem) } };
        if (Number(payload[F.GradingBlending]) is { } blending)
            color = color with { Grading = color.Grading with { Blending = blending } };
        if (Number(payload[F.GradingBalance]) is { } balance)
            color = color with { Grading = color.Grading with { Balance = balance } };
        var rendition = result.RenditionSettings;
        rendition = rendition with {
            PeakLimitEV = Number(payload[F.HdrPeakLimit]) ?? rendition.PeakLimitEV,
            SdrExposureEV = Number(payload[F.HdrSDRExposure]) ?? rendition.SdrExposureEV,
            SdrContrast = Number(payload[F.HdrSDRContrast]) ?? rendition.SdrContrast,
            SdrSaturation = Number(payload[F.HdrSDRSaturation]) ?? rendition.SdrSaturation
        };
        var effects = result.EffectSettings;
        effects = effects with {
            VignetteAmount = Number(payload[F.VignetteAmount]) ?? effects.VignetteAmount,
            VignetteMidpoint = Number(payload[F.VignetteMidpoint]) ?? effects.VignetteMidpoint,
            VignetteRoundness = Number(payload[F.VignetteRoundness]) ?? effects.VignetteRoundness,
            VignetteFeather = Number(payload[F.VignetteFeather]) ?? effects.VignetteFeather,
            VignetteHighlights = Number(payload[F.VignetteHighlights]) ?? effects.VignetteHighlights,
            GrainAmount = Number(payload[F.GrainAmount]) ?? effects.GrainAmount,
            GrainSize = Number(payload[F.GrainSize]) ?? effects.GrainSize,
            GrainRoughness = Number(payload[F.GrainRoughness]) ?? effects.GrainRoughness
        };
        var detail = result.DetailSettings;
        detail = detail with {
            Sharpening = Number(payload[F.Sharpening]) ?? detail.Sharpening,
            Clarity = DetailPercent(F.Clarity, detail.Clarity),
            Dehaze = DetailPercent(F.Dehaze, detail.Dehaze),
            Denoise = Number(payload[F.PostRGBDenoise]) ?? detail.Denoise
        };
        double DetailPercent(F field, double currentValue) => Number(payload[field]) is { } value && value != currentValue * 100
            ? value / 100 : currentValue;
        result = result.WithTone(tone).WithColor(color).WithRendition(rendition).WithEffects(effects).WithDetail(detail) with { Geometry = geometry };
        if (HDRLookValue(payload[F.HdrLook]) is { } look) result = result.WithLook(look);
        if (HDRCameraValue(payload[F.HdrCameraDevelopment]) is { } camera) {
            result = result.WithCameraDevelopment(current.CameraSettings with {
                CustomWhiteBalance = camera.CustomWhiteBalance, Temperature = camera.Temperature, Tint = camera.Tint,
                SensorExposure = camera.SensorExposure, FbddLevel = camera.FbddLevel
            });
        }
        if (!result.LookSettings.AssetIsAvailable(hdrLooksDirectory)) throw new AdjustmentTransferException(AdjustmentFailure.MissingLook, result.LookSettings.Name ?? "HDR LUT");
        if (!result.IsValid) throw new AdjustmentTransferException(AdjustmentFailure.Unrepresentable, "hdr.parameters");
        return result;
    }

    private static double Percent(double value) => Math.Round(value, 10, MidpointRounding.AwayFromZero);

    private static JsonElement CameraValue(HDRCameraDevelopmentSettings camera) => Value(new {
        version = 1, white_balance_mode = camera.CustomWhiteBalance ? "temperature" : "as_shot",
        temperature = camera.Temperature, tint = camera.Tint,
        exposure_reference = camera.SensorExposure ? "sensor" : "metadata", fbdd_level = camera.FbddLevel
    });

    private static Dictionary<F, JsonElement> Values(HDRSettings settings)
    {
        var tone = settings.ToneSettings;
        var color = settings.ColorSettings;
        var rendition = settings.RenditionSettings;
        var effects = settings.EffectSettings;
        var detail = settings.DetailSettings;
        var look = settings.LookSettings;
        var result = new Dictionary<F, JsonElement> {
            [F.HdrPeakLimit] = Value(rendition.PeakLimitEV), [F.HdrSDRExposure] = Value(rendition.SdrExposureEV),
            [F.HdrSDRContrast] = Value(rendition.SdrContrast), [F.HdrSDRSaturation] = Value(rendition.SdrSaturation),
            [F.Exposure] = Value(settings.Exposure), [F.Contrast] = Value(1 + settings.Contrast / 100),
            [F.Highlights] = Value(-settings.Highlights / 100), [F.Shadows] = Value(settings.Shadows / 100),
            [F.Saturation] = Value(1 + settings.Saturation / 100), [F.HdrTemperature] = Value(settings.Temperature),
            [F.HdrTint] = Value(settings.Tint), [F.CropX] = Value(settings.Geometry.CropX), [F.CropY] = Value(settings.Geometry.CropY),
            [F.CropWidth] = Value(settings.Geometry.CropWidth), [F.CropHeight] = Value(settings.Geometry.CropHeight),
            [F.QuarterTurns] = Value(settings.Geometry.QuarterTurns), [F.FlipHorizontal] = Value(settings.Geometry.FlipHorizontal),
            [F.FlipVertical] = Value(settings.Geometry.FlipVertical), [F.Straighten] = Value(settings.Geometry.StraightenDegrees),
            [F.PerspectiveHorizontal] = Value(settings.Geometry.PerspectiveHorizontal),
            [F.PerspectiveVertical] = Value(settings.Geometry.PerspectiveVertical),
            [F.BlackPoint] = Value(tone.BlackPoint), [F.WhitePoint] = Value(tone.WhitePoint),
            [F.SCurve] = Value(tone.CurveStrength / 100), [F.Curve] = AdjustmentTransferValues.CurveElement(tone.Curve),
            [F.CurveApplyToLuminosity] = Value(tone.Curve.ApplyToLuminosity),
            [F.CurveParametric] = AdjustmentTransferValues.ParametricElement(tone.Curve.Parametric),
            [F.GradingGlobal] = AdjustmentTransferValues.WheelElement(color.Grading.Global),
            [F.GradingBlending] = Value(color.Grading.Blending),
            [F.GradingBalance] = Value(color.Grading.Balance),
            [F.Vibrance] = Value(color.Vibrance), [F.Sharpening] = Value(detail.Sharpening),
            [F.Clarity] = Value(detail.Clarity * 100), [F.Dehaze] = Value(detail.Dehaze * 100),
            [F.PostRGBDenoise] = Value(detail.Denoise),
            [F.HdrLook] = look.IsDefault ? Value<object?>(null) : Value(new { sha256 = look.Sha256, name = look.Name, strength = look.Strength })
        };
        foreach (var field in AdjustmentFields.HDREffects)
            result[field] = Value(effects[(PhotoEffectParameter)((int)field-(int)F.VignetteAmount)]);
        foreach (var field in AdjustmentFields.HDRColor)
        {
            if (field.HslIndex() is { } index) result[field] = Value(color.Hsl.Value(index / 8, index % 8));
            if (field.GradingZone() is { } zone)
                result[field] = AdjustmentTransferValues.WheelElement(color.Grading[zone]);
        }
        return result;
    }
}
