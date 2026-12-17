using System.Text.Json;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

public sealed class AdjustmentFieldsSpecTests
{
    private static string ResolveSpecPath()
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
        {
            var candidate = Path.Combine(dir.FullName, "Shared", "specs", "adjustment-fields-v1.json");
            if (File.Exists(candidate)) return candidate;
        }
        throw new FileNotFoundException("Shared/specs/adjustment-fields-v1.json not found");
    }

    private static double? OptDouble(JsonElement element, string propertyName) =>
        element.TryGetProperty(propertyName, out var prop) && prop.ValueKind == JsonValueKind.Number
            ? prop.GetDouble()
            : null;

    private static string? OptString(JsonElement element, string propertyName) =>
        element.TryGetProperty(propertyName, out var prop) && prop.ValueKind == JsonValueKind.String
            ? prop.GetString()
            : null;

    [Fact]
    [Trait("Category", "Model")]
    public void GeneratedSpecAndProtocolMatchRuntimeJson()
    {
        using var document = JsonDocument.Parse(File.ReadAllText(ResolveSpecPath()));
        var root = document.RootElement;
        Assert.Equal(1, root.GetProperty("spec_version").GetInt32());

        var fields = root.GetProperty("fields").EnumerateArray().ToArray();
        Assert.Equal(120, fields.Length);

        var transferIds = new List<string>();
        var localIds = new List<string>();

        foreach (var entry in fields)
        {
            var fid = entry.GetProperty("field_id").GetString()!;
            var group = entry.GetProperty("group").GetString()!;
            var proto = entry.GetProperty("protocol");
            var winModel = entry.GetProperty("model").GetProperty("windows");

            var generated = AdjustmentFieldSpec.ForId(fid);
            Assert.NotNull(generated);
            Assert.Equal(group, generated!.Group);
            Assert.Equal(proto.GetProperty("transferable").GetBoolean(), generated.Protocol.Transferable);
            Assert.Equal(proto.GetProperty("nullable").GetBoolean(), generated.Protocol.Nullable);
            Assert.Equal(proto.GetProperty("exclusive_min").GetBoolean(), generated.Protocol.ExclusiveMin);
            Assert.Equal(proto.GetProperty("hdr_only").GetBoolean(), generated.Protocol.IsHdrOnly);
            Assert.Equal(OptDouble(proto, "min"), generated.Protocol.Min);
            Assert.Equal(OptDouble(proto, "max"), generated.Protocol.Max);

            AssertModelSpecMatchesJson(fid, generated.WindowsModel, winModel);

            if (proto.GetProperty("transferable").GetBoolean())
            {
                transferIds.Add(fid);
                var enumField = AdjustmentFields.Parse(fid);
                Assert.Equal(group, enumField.Group());
                Assert.Equal(proto.GetProperty("hdr_only").GetBoolean(), enumField.IsHDROnly());
                AssertProtocolRuntimeAcceptance(enumField, proto);
            }
            else
            {
                localIds.Add(fid);
            }
        }

        Assert.Equal(117, transferIds.Count);
        Assert.Equal(3, localIds.Count);
        Assert.Equal(transferIds.ToHashSet(), Enum.GetValues<AdjustmentField>().Select(f => f.ID()).ToHashSet());
        Assert.Equal(Enum.GetValues<AdjustmentField>().Length, transferIds.Count);
        Assert.Equal(localIds, AdjustmentFieldSpec.LocalOnlyFieldIds);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void EveryTransferableAdjustmentFieldHasNonEmptyPresentationTitle()
    {
        foreach (var field in Enum.GetValues<AdjustmentField>())
        {
            var title = AdjustmentTransferPresentation.Title(field);
            Assert.False(string.IsNullOrWhiteSpace(title), $"Missing presentation title for {field}");
        }

        Assert.Contains(Loc.Text("全局"), AdjustmentTransferPresentation.Title(AdjustmentField.GradingGlobal));
        Assert.Equal(Loc.Text("融合"), AdjustmentTransferPresentation.Title(AdjustmentField.GradingBlending));
        Assert.Equal(Loc.Text("平衡"), AdjustmentTransferPresentation.Title(AdjustmentField.GradingBalance));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void RuntimeModelObjectsMatchWindowsSpecJson()
    {
        using var document = JsonDocument.Parse(File.ReadAllText(ResolveSpecPath()));
        var specById = document.RootElement.GetProperty("fields").EnumerateArray()
            .ToDictionary(e => e.GetProperty("field_id").GetString()!, e => e);

        JsonElement WinModel(string fid) => specById[fid].GetProperty("model").GetProperty("windows");

        // Adjustments + ParameterSpec.All
        var adjustments = new Adjustments();
        var paramBindings = new (Parameter Param, string FieldId)[]
        {
            (Parameter.Strength, "looks.strength"),
            (Parameter.Exposure, "light.exposure"),
            (Parameter.Temperature, "color.white_balance.temperature_kelvin"),
            (Parameter.Tint, "color.white_balance.tint"),
            (Parameter.Contrast, "light.contrast"),
            (Parameter.Highlights, "light.highlights"),
            (Parameter.Shadows, "light.shadows"),
            (Parameter.ToneCurve, "light.s_curve"),
            (Parameter.Saturation, "color.saturation"),
            (Parameter.Sharpening, "detail.sharpening"),
        };
        foreach (var (param, fid) in paramBindings)
        {
            var m = WinModel(fid);
            var spec = ParameterSpec.All[(int)param];
            Assert.Equal(m.GetProperty("min").GetDouble(), spec.Min);
            Assert.Equal(m.GetProperty("max").GetDouble(), spec.Max);
            Assert.Equal(m.GetProperty("default").GetDouble(), adjustments[param]);
        }

        // PhotoEffectsSettings + PhotoEffectSpec.All
        var effects = new PhotoEffectsSettings();
        var effectBindings = new (PhotoEffectParameter Param, string FieldId)[]
        {
            (PhotoEffectParameter.VignetteAmount, "effects.vignette.amount"),
            (PhotoEffectParameter.VignetteMidpoint, "effects.vignette.midpoint"),
            (PhotoEffectParameter.VignetteRoundness, "effects.vignette.roundness"),
            (PhotoEffectParameter.VignetteFeather, "effects.vignette.feather"),
            (PhotoEffectParameter.VignetteHighlights, "effects.vignette.highlights"),
            (PhotoEffectParameter.GrainAmount, "effects.grain.amount"),
            (PhotoEffectParameter.GrainSize, "effects.grain.size"),
            (PhotoEffectParameter.GrainRoughness, "effects.grain.roughness"),
        };
        foreach (var (param, fid) in effectBindings)
        {
            var m = WinModel(fid);
            var spec = PhotoEffectSpec.For(param);
            Assert.Equal(m.GetProperty("min").GetDouble(), spec.Min);
            Assert.Equal(m.GetProperty("max").GetDouble(), spec.Max);
            Assert.Equal(m.GetProperty("default").GetDouble(), spec.DefaultValue);
            Assert.Equal(m.GetProperty("default").GetDouble(), effects[param]);
        }
        Assert.Throws<ArgumentOutOfRangeException>(() => new PhotoEffectsSettings(VignetteMidpoint: -1).NativeConfig());

        // ToneControlsSettings & AtmosphereSettings
        var tone = new ToneControlsSettings();
        Assert.Equal(WinModel("tone.black_point").GetProperty("default").GetDouble(), tone.BlackPoint);
        Assert.Equal(WinModel("tone.white_point").GetProperty("default").GetDouble(), tone.WhitePoint);
        Assert.Equal(WinModel("color.vibrance").GetProperty("default").GetDouble(), tone.Vibrance);
        Assert.Throws<ArgumentOutOfRangeException>(() => new ToneControlsSettings(BlackPoint: 101).NativeConfig());

        var atmosphere = new AtmosphereSettings();
        Assert.Equal(WinModel("effects.clarity").GetProperty("default").GetDouble(), atmosphere.Clarity);
        Assert.Equal(WinModel("effects.dehaze").GetProperty("default").GetDouble(), atmosphere.Dehaze);
        Assert.Throws<ArgumentOutOfRangeException>(() => new AtmosphereSettings(Dehaze: -101).NativeConfig());

        // GeometrySettings
        var geo = new GeometrySettings();
        Assert.Equal(WinModel("geometry.crop.x").GetProperty("default").GetDouble(), geo.CropX);
        Assert.Equal(WinModel("geometry.crop.y").GetProperty("default").GetDouble(), geo.CropY);
        Assert.Equal(WinModel("geometry.crop.width").GetProperty("default").GetDouble(), geo.CropWidth);
        Assert.Equal(WinModel("geometry.crop.height").GetProperty("default").GetDouble(), geo.CropHeight);
        Assert.Equal(WinModel("geometry.quarter_turns").GetProperty("default").GetInt32(), geo.QuarterTurns);
        Assert.Equal(WinModel("geometry.flip_horizontal").GetProperty("default").GetBoolean(), geo.FlipHorizontal);
        Assert.Equal(WinModel("geometry.flip_vertical").GetProperty("default").GetBoolean(), geo.FlipVertical);
        Assert.Equal(WinModel("geometry.straighten_degrees").GetProperty("default").GetDouble(), geo.StraightenDegrees);
        Assert.Equal(WinModel("geometry.perspective.horizontal").GetProperty("default").GetDouble(), geo.PerspectiveHorizontal);
        Assert.Equal(WinModel("geometry.perspective.vertical").GetProperty("default").GetDouble(), geo.PerspectiveVertical);
        Assert.Throws<ArgumentOutOfRangeException>(() => new GeometrySettings(QuarterTurns: 4).NativeConfig());

        // ColorGradingSettings, ToneCurveSettings, DenoiseSettings, HDRSettings + HDRRenditionSpec.All
        var grading = new ColorGradingSettings();
        Assert.True(grading.IsValid);
        Assert.False(new ColorGradingWheel(360, 0).IsValid);
        Assert.Equal(WinModel("color.grading.blending").GetProperty("default").GetDouble(), grading.Blending);
        Assert.Equal(WinModel("color.grading.balance").GetProperty("default").GetDouble(), grading.Balance);
        Assert.Equal(WinModel("local.ai_denoise_strength").GetProperty("default").GetDouble(), adjustments.AIDenoiseStrength);

        var curve = new ToneCurveSettings();
        Assert.True(curve.IsDefault);
        Assert.Equal(WinModel("light.curve.apply_to_luminosity").GetProperty("default").GetBoolean(), curve.ApplyToLuminosity);
        Assert.Throws<ArgumentOutOfRangeException>(() => new ToneCurveShape(ToneCurveMode.Custom, []));

        var denoise = new DenoiseSettings();
        var waveletDef = WinModel("detail.denoise.wavelet").GetProperty("default");
        Assert.Equal(waveletDef.GetProperty("enabled").GetBoolean(), denoise.Enabled);
        Assert.Equal(waveletDef.GetProperty("luma").GetDouble(), denoise.Luma);
        Assert.Equal(waveletDef.GetProperty("chroma").GetDouble(), denoise.Chroma);
        Assert.Equal(waveletDef.GetProperty("coarse").GetDouble(), denoise.Coarse);
        Assert.Throws<ArgumentOutOfRangeException>(() => new DenoiseSettings(Luma: 101).NativeConfig());

        var hdr = new HDRSettings();
        Assert.True(hdr.IsValid);
        var hdrRenditionBindings = new (HDRRenditionParameter Param, string FieldId)[]
        {
            (HDRRenditionParameter.PeakLimitEV, "hdr.peak_limit_ev"),
            (HDRRenditionParameter.SdrExposureEV, "hdr.sdr_exposure_ev"),
            (HDRRenditionParameter.SdrContrast, "hdr.sdr_contrast"),
            (HDRRenditionParameter.SdrSaturation, "hdr.sdr_saturation"),
        };
        foreach (var (param, fid) in hdrRenditionBindings)
        {
            var m = WinModel(fid);
            var spec = HDRRenditionSpec.For(param);
            Assert.Equal(m.GetProperty("min").GetDouble(), spec.Min);
            Assert.Equal(m.GetProperty("max").GetDouble(), spec.Max);
        }

        // v0.14.0 models & SubFields
        Assert.Equal(WinModel("effects.texture").GetProperty("default").GetDouble(), atmosphere.Texture);
        Assert.Throws<ArgumentOutOfRangeException>(() => new AtmosphereSettings(Texture: 101).NativeConfig());

        var cal = new CameraCalibrationSettings();
        Assert.Equal(WinModel("color.calibration.shadow_tint").GetProperty("default").GetDouble(), cal.ShadowTint);
        Assert.Equal(WinModel("color.calibration.blue_saturation").GetProperty("default").GetDouble(), cal.BlueSaturation);
        Assert.Throws<ArgumentOutOfRangeException>(() => new CameraCalibrationSettings(ShadowTint: -101).Validate());

        Assert.True(new PointColorSettings().IsDefault);
        Assert.Throws<ArgumentOutOfRangeException>(() => new PointColorSwatch(SrcHue: 360).Validate());
        Assert.Throws<ArgumentOutOfRangeException>(() => new PointColorSwatch(SrcSaturation: 1.1).Validate());
        Assert.Throws<ArgumentOutOfRangeException>(() =>
            new PointColorSettings(Enumerable.Range(0, AdjustmentFieldSpec.SubFields.PointColor.MaxSwatches + 1).Select(_ => new PointColorSwatch()).ToArray()).Validate());

        var sel = new SelectiveColorSettings();
        Assert.Equal("relative", sel.Method.WireValue());
        Assert.Throws<ArgumentOutOfRangeException>(() => new SelectiveColorBand(Cyan: 101).Validate());

        var bw = new BwMixerSettings();
        Assert.Equal(WinModel("color.bw.enabled").GetProperty("default").GetBoolean(), bw.Enabled);
        Assert.Throws<ArgumentOutOfRangeException>(() => new BwMixerWeights(Red: -101).Validate());

        var sv2 = new SharpenV2Settings();
        Assert.Equal(WinModel("detail.sharpening.luminance_v2").GetProperty("default").GetBoolean(), sv2.LuminanceV2);
        Assert.Equal(WinModel("detail.sharpening.radius").GetProperty("default").GetDouble(), sv2.Radius);
        Assert.Equal(WinModel("detail.sharpening.detail").GetProperty("default").GetDouble(), sv2.Detail);
        Assert.Equal(WinModel("detail.sharpening.masking").GetProperty("default").GetDouble(), sv2.Masking);
        Assert.Throws<ArgumentOutOfRangeException>(() => new SharpenV2Settings(Radius: 0.4).Validate());

        var fo = new FilmOpticsSettings();
        Assert.Equal(WinModel("effects.halation.amount").GetProperty("default").GetDouble(), fo.HalationAmount);
        Assert.Equal(WinModel("effects.halation.threshold").GetProperty("default").GetDouble(), fo.HalationThreshold);
        Assert.Equal(WinModel("effects.halation.radius").GetProperty("default").GetDouble(), fo.HalationRadius);
        Assert.Equal(WinModel("effects.halation.hue").GetProperty("default").GetDouble(), fo.HalationHue);
        Assert.Equal(WinModel("effects.bloom.amount").GetProperty("default").GetDouble(), fo.BloomAmount);
        Assert.Equal(WinModel("effects.bloom.threshold").GetProperty("default").GetDouble(), fo.BloomThreshold);
        Assert.Equal(WinModel("effects.bloom.radius").GetProperty("default").GetDouble(), fo.BloomRadius);
        Assert.Throws<ArgumentOutOfRangeException>(() => new FilmOpticsSettings(BloomRadius: 101).Validate());

        Assert.Equal(WinModel("effects.grain.tone_curve").GetProperty("default").GetString(), effects.GrainToneCurve.WireValue());
        Assert.Equal(WinModel("effects.grain.format_preset").GetProperty("default").GetString(), effects.GrainFormatPreset.WireValue());

        var lens = new LensSettings();
        Assert.Equal(WinModel("geometry.lens.defringe_purple_amount").GetProperty("default").GetDouble(), lens.DefringePurpleAmount);
        Assert.Equal(WinModel("geometry.lens.defringe_purple_hue").GetProperty("default").GetDouble(), lens.DefringePurpleHue);
        Assert.Equal(WinModel("geometry.lens.defringe_green_amount").GetProperty("default").GetDouble(), lens.DefringeGreenAmount);
        Assert.Equal(WinModel("geometry.lens.defringe_green_hue").GetProperty("default").GetDouble(), lens.DefringeGreenHue);
        Assert.Throws<ArgumentOutOfRangeException>(() => new LensSettings(DefringePurpleAmount: 21).Validate());
    }

    [Fact]
    [Trait("Category", "Model")]
    public void AnalogCopyPastePresetRoundTripSummaryAndValidation()
    {
        Assert.Equal("Shadow-Retaining Mist", OpticalDiffusionSettings.Default.Family);
        Assert.Equal("Light 1/4", OpticalDiffusionSettings.Default.Preset);

        var diff = new OpticalDiffusionSettings(
            Enabled: true, Family: "Shadow-Retaining Mist", Preset: "Light 1/4", Intensity: 1.25,
            FocalMm: 50.0, EdgeMode: "repeated", EdgeGain: 1.15, HighlightBoostEv: 0.5,
            HighlightRecovery: new AnalogHighlightRecoverySettings(Enabled: true, Radius: 10.0, Saturation: 1.75, ClipStart: 1.0));
        var film = new FilmEmulsionSettings(
            Enabled: true, Stock: "Portra 400", PrintProfile: "Kodak 2383", Format: "35mm",
            Strength: 0.85, ExposureEv: 0.25,
            Halation: new AnalogHalationSettings(Enabled: true, Amount: 0.75, ThresholdEv: 1.4, RadiusScale: 1.2, AmberRatio: 0.3),
            Grain: new AnalogGrainSettings(Enabled: true, Amount: 0.8, Iso: 400.0, ChromaCoupling: 0.5, ExposureCoupling: 1.1, Seed: 42),
            Lab: new AnalogLabSettings(Vibrance: 0.15, Density: -0.1, Separation: 0.2),
            Acutance: new AnalogAcutanceSettings(Enabled: true, Amount: 0.4, Radius: 1.5, Ringing: 0.2));

        var identity = new OriginalIdentity("analog-src.ARW", 1, 2, 3);
        var srcSnap = new Adjustments().Capture() with {
            OpticalDiffusion = diff.ToJsonElement(),
            FilmEmulsion = film.ToJsonElement()
        };
        var ctx = new AdjustmentTransferContext("analog-src.ARW", IsRaw: true, AnalogAvailable: true);

        var payload = AdjustmentTransfer.Capture(AdjustmentScope.Modified, new SavedEdit(identity, srcSnap, null), ctx);
        Assert.True(payload.Fields.SetEquals([AdjustmentField.OpticalDiffusion, AdjustmentField.FilmEmulsion]));

        var decoded = AdjustmentPayload.Parse(payload.ToJson());
        var applied = AdjustmentTransfer.Prepare(decoded, new SavedEdit(identity, new Adjustments().Capture(), null), ctx);
        Assert.Equal(diff, OpticalDiffusionSettings.FromJson(applied.Settings.OpticalDiffusion));
        Assert.Equal(film, FilmEmulsionSettings.FromJson(applied.Settings.FilmEmulsion));

        var summary = new AdjustmentSummary(decoded, System.Globalization.CultureInfo.GetCultureInfo("zh-Hans"), key => key, analogAvailable: true);
        Assert.Equal("Shadow-Retaining Mist · Light 1/4 · 125%", summary.ValueText(AdjustmentField.OpticalDiffusion));
        Assert.Equal("Portra 400 · 35mm · 85%", summary.ValueText(AdjustmentField.FilmEmulsion));

        var omittedDiffPayload = new AdjustmentPayload(
            new AdjustmentSource("omitted.ARW", IsRaw: true, ProcessingVersion: 3),
            new Dictionary<AdjustmentField, JsonElement> {
                [AdjustmentField.OpticalDiffusion] = AdjustmentPayload.Value(new { enabled = true })
            });
        var omittedSummary = new AdjustmentSummary(omittedDiffPayload, System.Globalization.CultureInfo.GetCultureInfo("zh-Hans"), key => key, analogAvailable: true);
        Assert.Equal("Shadow-Retaining Mist · Light 1/4 · 100%", omittedSummary.ValueText(AdjustmentField.OpticalDiffusion));

        var clearPayload = new AdjustmentPayload(
            new AdjustmentSource("clear.ARW", IsRaw: true, ProcessingVersion: 3),
            new Dictionary<AdjustmentField, JsonElement> {
                [AdjustmentField.OpticalDiffusion] = AdjustmentPayload.Value<object?>(null),
                [AdjustmentField.FilmEmulsion] = AdjustmentPayload.Value<object?>(null)
            });
        var cleared = AdjustmentTransfer.Prepare(clearPayload, applied, ctx);
        Assert.Null(cleared.Settings.OpticalDiffusion);
        Assert.Null(cleared.Settings.FilmEmulsion);

        var badSource = new AdjustmentSource("bad.ARW", IsRaw: true, ProcessingVersion: 3);
        Assert.Throws<AdjustmentTransferException>(() => new AdjustmentPayload(badSource, new Dictionary<AdjustmentField, JsonElement> {
            [AdjustmentField.OpticalDiffusion] = AdjustmentPayload.Value(new { enabled = true, intensity = 5.0 })
        }));
        Assert.Throws<AdjustmentTransferException>(() => new AdjustmentPayload(badSource, new Dictionary<AdjustmentField, JsonElement> {
            [AdjustmentField.OpticalDiffusion] = AdjustmentPayload.Value(new { enabled = true, bogus = 1 })
        }));
        Assert.Throws<AdjustmentTransferException>(() => new AdjustmentPayload(badSource, new Dictionary<AdjustmentField, JsonElement> {
            [AdjustmentField.FilmEmulsion] = AdjustmentPayload.Value(new { enabled = true, format = "999mm" })
        }));
        Assert.Throws<AdjustmentTransferException>(() => new AdjustmentPayload(badSource, new Dictionary<AdjustmentField, JsonElement> {
            [AdjustmentField.FilmEmulsion] = AdjustmentPayload.Value(new { enabled = true, grain = new { seed = -1 } })
        }));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void AnalogTransferOmittedGrainAndDisabledNormalization()
    {
        Assert.False(new AnalogGrainSettings().Enabled);
        Assert.False(FilmEmulsionSettings.Default.EffectiveGrain.Enabled);

        var identity = new OriginalIdentity("analog-norm.ARW", 1, 2, 3);
        var ctx = new AdjustmentTransferContext("analog-norm.ARW", IsRaw: true, AnalogAvailable: true);
        var source = new AdjustmentSource("omitted-grain.ARW", IsRaw: true, ProcessingVersion: 3);

        var omittedGrainPayload = new AdjustmentPayload(source, new Dictionary<AdjustmentField, JsonElement> {
            [AdjustmentField.FilmEmulsion] = AdjustmentPayload.Value(new {
                enabled = true,
                stock = "Portra 400",
                format = "35mm",
                strength = 0.85
            })
        });
        var applied = AdjustmentTransfer.Prepare(omittedGrainPayload, new SavedEdit(identity, new Adjustments().Capture(), null), ctx);
        var appliedFilm = FilmEmulsionSettings.FromJson(applied.Settings.FilmEmulsion);
        Assert.True(appliedFilm.Enabled);
        Assert.Equal("Portra 400", appliedFilm.Stock);
        Assert.False(appliedFilm.EffectiveGrain.Enabled);

        // Pasting explicit disabled default objects must normalize back to null so Capture(Modified) stays clean.
        var disabledPayload = new AdjustmentPayload(source, new Dictionary<AdjustmentField, JsonElement> {
            [AdjustmentField.OpticalDiffusion] = AdjustmentPayload.Value(new { enabled = false }),
            [AdjustmentField.FilmEmulsion] = AdjustmentPayload.Value(new { enabled = false })
        });
        var normalized = AdjustmentTransfer.Prepare(disabledPayload, applied, ctx);
        Assert.Null(normalized.Settings.OpticalDiffusion);
        Assert.Null(normalized.Settings.FilmEmulsion);

        var err = Assert.Throws<AdjustmentTransferException>(() =>
            AdjustmentTransfer.Capture(AdjustmentScope.Modified, normalized, ctx));
        Assert.Equal(AdjustmentFailure.EmptyScope, err.Failure);
    }

    private static void AssertModelSpecMatchesJson(string fid, AdjustmentFieldModelSpec actual, JsonElement json)
    {
        Assert.Equal(json.GetProperty("supported").GetBoolean(), actual.Supported);
        var modes = json.GetProperty("modes").EnumerateArray().Select(x => x.GetString()!).ToArray();
        Assert.Equal(modes, actual.Modes);
        Assert.Equal(json.GetProperty("storage_type").GetString(), actual.StorageType);
        Assert.Equal(json.GetProperty("nullable").GetBoolean(), actual.Nullable);
        Assert.Equal(OptDouble(json, "min"), actual.Min);
        Assert.Equal(OptDouble(json, "max"), actual.Max);
        Assert.Equal(json.GetProperty("scale_from_protocol").GetString(), actual.ScaleFromProtocol);
        Assert.Equal(json.GetProperty("quantization").GetString(), actual.Quantization.ToString().ToLowerInvariant());
        Assert.Equal(OptDouble(json, "hdr_min"), actual.HdrMin);
        Assert.Equal(OptDouble(json, "hdr_max"), actual.HdrMax);
        Assert.Equal(OptDouble(json, "hdr_default"), actual.HdrDefaultNumber);
        Assert.Equal(OptString(json, "hdr_scale_from_protocol"), actual.HdrScaleFromProtocol);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void V25SelfDescribingCapabilitiesAndDescriptorsMatchSingleSourceSpec()
    {
        var caps = AdjustmentFieldSpec.V25Capabilities;
        Assert.Equal(25, caps.RecipeSchemaVersion);
        Assert.Equal(1, caps.IpcProtocolVersion);
        Assert.Equal(120, caps.TotalParameters);
        Assert.Equal(117, caps.TransferableParameters);
        Assert.Equal(3, caps.LocalOnlyParameters);
        Assert.Equal(["user", "agent_mcp", "agent_cli", "agent_assistant"], caps.ProvenanceSources);

        var exposure = Assert.IsType<AdjustmentParameterDescriptorV25>(caps.DescriptorForId("light.exposure"));
        Assert.False(exposure.Readonly);
        Assert.True(exposure.Transferable);
        Assert.Equal("EV", exposure.WindowsUI.Unit);
        Assert.Equal(-5.0, exposure.WindowsUI.Min);
        Assert.Equal(5.0, exposure.WindowsUI.Max);
        Assert.Equal(0.01, exposure.WindowsUI.Step);

        var curve = Assert.IsType<AdjustmentParameterDescriptorV25>(caps.DescriptorForId("light.curve"));
        Assert.Equal(0.001, curve.WindowsUI.SubSteps["coordinate"]);
    }

    private static void AssertProtocolRuntimeAcceptance(AdjustmentField field, JsonElement proto)
    {
        var isHdr = proto.GetProperty("hdr_only").GetBoolean();
        var source = new AdjustmentSource("spec-probe", !isHdr, 3, null, isHdr ? 7 : null);
        var nullable = proto.GetProperty("nullable").GetBoolean();
        if (nullable && field != AdjustmentField.Tint)
        {
            _ = new AdjustmentPayload(source, new Dictionary<AdjustmentField, JsonElement> { [field] = AdjustmentPayload.Value<object?>(null) });
        }
        else if (!nullable)
        {
            Assert.Throws<AdjustmentTransferException>(() =>
                new AdjustmentPayload(source, new Dictionary<AdjustmentField, JsonElement> { [field] = AdjustmentPayload.Value<object?>(null) }));
        }

        var valueType = proto.GetProperty("value_type").GetString();
        if ((valueType is "number" or "integer") && OptDouble(proto, "min") is { } minV && OptDouble(proto, "max") is { } maxV)
        {
            var exclusiveMin = proto.GetProperty("exclusive_min").GetBoolean();
            if (field is not (AdjustmentField.Temperature or AdjustmentField.Tint))
            {
                var loTest = exclusiveMin ? minV : minV - 1.0;
                Assert.Throws<AdjustmentTransferException>(() =>
                    new AdjustmentPayload(source, new Dictionary<AdjustmentField, JsonElement> { [field] = AdjustmentPayload.Value(loTest) }));
                Assert.Throws<AdjustmentTransferException>(() =>
                    new AdjustmentPayload(source, new Dictionary<AdjustmentField, JsonElement> { [field] = AdjustmentPayload.Value(maxV + 1.0) }));
                if (!exclusiveMin)
                {
                    _ = new AdjustmentPayload(source, new Dictionary<AdjustmentField, JsonElement> { [field] = AdjustmentPayload.Value(minV) });
                }
                _ = new AdjustmentPayload(source, new Dictionary<AdjustmentField, JsonElement> { [field] = AdjustmentPayload.Value(maxV) });
            }
        }
    }
}
