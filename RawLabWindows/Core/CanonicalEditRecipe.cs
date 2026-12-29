using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

internal static class CanonicalEditRecipe
{
    private static readonly JsonSerializerOptions SerializerOptions = new()
    {
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull
    };

    internal static string ProcessingStateJson(int processingVersion, string? exposureMode = null, string? aiDenoiseMode = null)
    {
        Dictionary<string, object?>? edits = null;
        if (exposureMode != null)
        {
            edits ??= new Dictionary<string, object?>();
            edits["exposure"] = new { mode = exposureMode };
        }
        if (!string.IsNullOrEmpty(aiDenoiseMode))
        {
            edits ??= new Dictionary<string, object?>();
            edits["denoise"] = new { ai_denoise_mode = aiDenoiseMode };
        }
        var payload = new
        {
            processing = new ProcessingPayload("rawlab", Math.Clamp(processingVersion, 1, ProcessingIdentity.MaxSupportedVersion), "standard"),
            edits
        };
        return JsonSerializer.Serialize(payload, SerializerOptions);
    }

    internal static string CompatibilityPreviewStateJson(int processingVersion, string exposureMode, string? lutPath, double lutStrength)
    {
        var payload = new
        {
            processing = new ProcessingPayload("rawlab", Math.Clamp(processingVersion, 1, ProcessingIdentity.MaxSupportedVersion), "standard"),
            edits = new
            {
                exposure = new ExposurePayload(exposureMode, 0, 1),
                look = new LookPayload(lutPath, lutStrength)
            }
        };
        return JsonSerializer.Serialize(payload, SerializerOptions);
    }

    internal static string Encode(Adjustments settings, bool isRaster, bool includeDenoise = true, OutputSharpening outputSharpening = OutputSharpening.Off, string? inputPath = null, string? outputPath = null, ExportFormat? outputFormat = null, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, string? inputProfilePath = null, bool includeInputProfile = true) =>
        EncodeCore(settings, isRaster, includeDenoise, outputSharpening, lutPath: null, includeSessionState: false, inputPath: inputPath, outputPath: outputPath, outputFormat: outputFormat, tiffCompression: tiffCompression, exportColorSpace: exportColorSpace, inputProfilePath: inputProfilePath, includeInputProfile: includeInputProfile);

    internal static void ValidateRecipeJson(string recipeJson)
    {
        if (!Native.IsNativeLibraryAvailable()) return;
        Native.DcpBlob errBlob = default;
        var st = Native.sony2fuji_edit_recipe_validate_json(recipeJson, ref errBlob);
        if (st != 0)
        {
            var (_, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob, "Invalid edit recipe.");
            throw new InvalidDataException(message);
        }
        _ = Native.ConsumeBlobUtf8(ref errBlob);
    }

    internal static string CanonicalizeRecipeJson(string recipeJson)
    {
        if (!Native.IsNativeLibraryAvailable()) return recipeJson;
        Native.DcpBlob outBlob = default, errBlob = default;
        var st = Native.sony2fuji_edit_recipe_canonicalize_json(recipeJson, ref outBlob, ref errBlob);
        var canonical = Native.ConsumeBlobUtf8(ref outBlob);
        if (st != 0)
        {
            var (_, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob, "Invalid edit recipe.");
            throw new InvalidDataException(message);
        }
        _ = Native.ConsumeBlobUtf8(ref errBlob);
        return canonical;
    }

    internal static string ToTransferPayloadJson(string recipeJson)
    {
        if (!Native.IsNativeLibraryAvailable())
            throw new InvalidOperationException("Native library unavailable.");
        Native.DcpBlob outBlob = default, errBlob = default;
        var st = Native.sony2fuji_edit_recipe_to_transfer_payload_json(recipeJson, ref outBlob, ref errBlob);
        var payload = Native.ConsumeBlobUtf8(ref outBlob);
        if (st != 0)
        {
            var (_, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob, "Cannot convert recipe to transfer payload.");
            throw new InvalidDataException(message);
        }
        _ = Native.ConsumeBlobUtf8(ref errBlob);
        return payload;
    }

    internal static string EncodeState(Adjustments settings, bool isRaster, bool includeDenoise = true, OutputSharpening outputSharpening = OutputSharpening.Off, string? lutPath = null, ExportFormat? outputFormat = null, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, string? inputProfilePath = null, bool includeInputProfile = true) =>
        EncodeCore(settings, isRaster, includeDenoise, outputSharpening, lutPath, includeSessionState: true, outputFormat: outputFormat, tiffCompression: tiffCompression, exportColorSpace: exportColorSpace, inputProfilePath: inputProfilePath, includeInputProfile: includeInputProfile);

    internal static string EncodeStage4ProbeState(Adjustments settings, bool isRaster, string? _lutPath = null, string? inputProfilePath = null, bool includeInputProfile = true) =>
        EncodeCore(Stage4ProbeSettings(settings, isRaster), isRaster, includeDenoise: true, OutputSharpening.Off, lutPath: null, includeSessionState: true, inputProfilePath: inputProfilePath, includeInputProfile: includeInputProfile);

    /// <summary>
    /// 识别主体用的调整：保留白平衡、曝光、镜头校正、相机校准和污点修复，清掉风格、局部调整、裁剪旋转和降噪。
    /// 单色或极端影调会让识别变差；蒙版坐标在镜头校正之后、裁剪和旋转之前；降噪不移动画面，只会让识别变慢。
    /// </summary>
    internal static Adjustments SubjectPictureSettings(Adjustments settings, bool isRaster)
    {
        var neutral = Stage4ProbeSettings(settings, isRaster);
        neutral.Geometry = new();
        neutral.Denoise = new();
        neutral.AIDenoiseEnabled = false;
        neutral.DisplayChromaDenoise = 0;
        neutral.OpticalDiffusionJson = null;
        return neutral;
    }

    private static Adjustments Stage4ProbeSettings(Adjustments settings, bool isRaster)
    {
        var snap = settings.Capture().Copy();
        if (settings.MasterRecipeID != null)
        {
            var scale = settings[Parameter.Strength];
            snap.Values[(int)Parameter.Exposure] = Math.Clamp(
                snap.Values[(int)Parameter.Exposure] * scale,
                ParameterSpec.All[(int)Parameter.Exposure].Min,
                ParameterSpec.All[(int)Parameter.Exposure].Max);
            snap.Values[(int)Parameter.Highlights] = Math.Clamp(
                snap.Values[(int)Parameter.Highlights] * scale,
                ParameterSpec.All[(int)Parameter.Highlights].Min,
                ParameterSpec.All[(int)Parameter.Highlights].Max);
            snap.Values[(int)Parameter.Shadows] = Math.Clamp(
                snap.Values[(int)Parameter.Shadows] * scale,
                ParameterSpec.All[(int)Parameter.Shadows].Min,
                ParameterSpec.All[(int)Parameter.Shadows].Max);
            var tintOffset = settings[Parameter.Tint] * scale;
            if (!isRaster && tintOffset != 0 && settings.AsShot is { } asShot)
            {
                snap.Values[(int)Parameter.Tint] = Math.Clamp(asShot.Tint + tintOffset, -150.0, 150.0);
                snap = snap with { CameraWhiteBalance = false };
            }
        }

        var renderedCalibration = settings.RenderCalibration;
        snap = snap with
        {
            MasterRecipeID = null,
            MasterRecipeSettingsVersion = 3,
            CameraCalibration = renderedCalibration.IsDefault ? null : renderedCalibration,
            Hsl = new HslSettings(),
            PointColor = null,
            SelectiveColor = null,
            BwMixer = null,
            ColorGrading = null,
            Effects = null,
            FilmOptics = null,
            FilmEmulsion = null,
            Curve = null,
            ToneControls = null,
            Atmosphere = null,
            LocalMasks = null,
        };
        var probe = Adjustments.FromSnapshot(snap);
        probe.Set(Parameter.Contrast, 1.0);
        probe.Set(Parameter.Saturation, 1.0);
        probe.Set(Parameter.ToneCurve, 0.0);
        return probe;
    }

    private static string EncodeCore(Adjustments settings, bool isRaster, bool includeDenoise, OutputSharpening outputSharpening, string? lutPath, bool includeSessionState, string? inputPath = null, string? outputPath = null, ExportFormat? outputFormat = null, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, string? inputProfilePath = null, bool includeInputProfile = true)
    {
        var processingVersion = ProcessingIdentity.Require(settings.Processing).Version;
        if (!Enum.IsDefined(settings.X3fMode))
            throw new ArgumentOutOfRangeException(nameof(settings), "Invalid X3F rendering mode");

        var tone = settings.RenderToneControls;
        var atmosphere = settings.RenderAtmosphere;
        var grading = settings.RenderGrading;
        var curve = settings.RenderCurve;
        var hsl = settings.RenderHsl;
        var geometry = settings.Geometry;
        var effects = settings.RenderEffects;
        var denoise = settings.Denoise;
        var calibration = settings.RenderCalibration;
        var pointColor = settings.PointColor;
        var selectiveColor = settings.RenderSelectiveColor;
        var bwMixer = settings.BwMixer;
        var sharpenV2 = settings.SharpenV2;
        var filmOptics = settings.RenderFilmOptics;
        var localMasks = settings.LocalMasks.NormalizedOrNull();
        var spotHeal = settings.SpotHeal.NormalizedOrNull();

        _ = tone.NativeConfig();
        _ = atmosphere.NativeConfig();
        _ = grading.NativeConfig();
        _ = curve.Master.NativeConfig();
        _ = curve.Channels.Red.NativeConfig();
        _ = curve.Channels.Green.NativeConfig();
        _ = curve.Channels.Blue.NativeConfig();
        _ = hsl.NativeConfig();
        _ = geometry.NativeConfig();
        _ = effects.NativeConfig();
        _ = denoise.NativeConfig();
        settings.Lens.Validate();
        calibration.Validate();
        pointColor.Validate();
        selectiveColor.Validate();
        bwMixer.Validate();
        sharpenV2.Validate();
        filmOptics.Validate();

        var hslValues = hsl.Values;
        var exposureMode = isRaster ? "sensor" : settings.ExposureMode switch { 0 => "scene", 1 => "preview", 2 => "sensor", _ => "preview_display" };

        var channels = curve.Channels.IsDefault
            ? null
            : new CurveChannelsPayload(
                Red: ToCurveShapePayload(curve.Channels.Red),
                Green: ToCurveShapePayload(curve.Channels.Green),
                Blue: ToCurveShapePayload(curve.Channels.Blue));

        var rasterRelativeActive = isRaster && settings.MasterRecipeID == null &&
            (settings[Parameter.Temperature] != 6500 || settings[Parameter.Tint] != 0);
        if (rasterRelativeActive &&
            (!double.IsFinite(settings[Parameter.Temperature]) || settings[Parameter.Temperature] is < 2000 or > 50000 ||
             !double.IsFinite(settings[Parameter.Tint]) || settings[Parameter.Tint] is < -150 or > 150))
            throw new ArgumentOutOfRangeException(nameof(settings), "Invalid raster relative white balance");
        var hasV12Features = curve.HasV2Extensions || grading.HasV2Extensions || rasterRelativeActive || outputSharpening != OutputSharpening.Off;
        var hasHalation = filmOptics.HalationAmount != 0 || filmOptics.HalationThreshold != 75 ||
            filmOptics.HalationRadius != 35 || filmOptics.HalationHue != 0;
        var hasBloom = filmOptics.BloomAmount != 0 || filmOptics.BloomThreshold != 70 || filmOptics.BloomRadius != 40;
        var hasV22Features = localMasks != null || spotHeal != null;
        var hasV14Features = !calibration.IsDefault || !pointColor.IsDefault || !selectiveColor.IsDefault ||
            !bwMixer.IsDefault || !sharpenV2.IsDefault || !filmOptics.IsDefault ||
            atmosphere.Texture != 0 || effects.GrainToneCurve != GrainToneCurve.Legacy ||
            effects.GrainFormatPreset != GrainFormatPreset.Custom || settings.Lens.HasDefringeSettings;
        var profileId = string.IsNullOrEmpty(settings.Lens.CoreProfileId) ? null : settings.Lens.CoreProfileId;
        var scale = settings.MasterRecipeID == null ? 1.0 : settings[Parameter.Strength];

        WhiteBalancePayload whiteBalance;
        MasterRecipePayload? masterRecipe = null;
        if (isRaster)
        {
            whiteBalance = rasterRelativeActive
                ? new WhiteBalancePayload("relative", RelativeTemperature: settings[Parameter.Temperature], RelativeTint: settings[Parameter.Tint])
                : new WhiteBalancePayload("none");
        }
        else if (includeSessionState && settings.MasterRecipeID != null)
        {
            var customWb = !settings.CameraWhiteBalance;
            var strength = Math.Clamp(settings[Parameter.Strength], 0.0, 2.0);
            var tint = settings[Parameter.Tint];
            whiteBalance = new WhiteBalancePayload("camera");
            masterRecipe = new MasterRecipePayload(
                Active: true,
                Strength: strength,
                CustomWb: customWb,
                TemperatureKelvin: customWb ? settings[Parameter.Temperature] : 6500.0,
                Tint: (!customWb && (strength == 0.0 || tint == 0.0)) ? 0.0 : tint,
                UncalibratedFallback: "error");
        }
        else if (includeSessionState && !settings.CameraWhiteBalance)
        {
            whiteBalance = new WhiteBalancePayload("temperature", TemperatureKelvin: settings[Parameter.Temperature], Tint: settings[Parameter.Tint]);
        }
        else
        {
            whiteBalance = new WhiteBalancePayload("camera");
        }

        double? aiDenoiseBlend = includeSessionState
            ? (settings.AIDenoiseEnabled ? Math.Clamp(settings.AIDenoiseStrength / 100.0, 0.0, 1.0) : 1.0)
            : null;

        var opticalDiffusionElement = ParseEnabledAnalogJson(settings.OpticalDiffusionJson);
        var filmEmulsionElement = ParseEnabledAnalogJson(settings.FilmEmulsionJson);
        var hasV21Features = opticalDiffusionElement.HasValue || filmEmulsionElement.HasValue;
        var hasNegativeScan = filmEmulsionElement.HasValue && FilmEmulsionSettings.FromJson(filmEmulsionElement).UsesNegativeScan;

        var resolvedOutputFormat = outputFormat ?? (outputPath != null ? ExportFormatExtensions.FromPath(outputPath) : null);
        var outputFormatWire = resolvedOutputFormat switch
        {
            ExportFormat.Jpeg or ExportFormat.HdrJpeg or ExportFormat.SdrJpeg => "jpeg",
            ExportFormat.Png => "png",
            ExportFormat.Tiff => "tiff",
            ExportFormat.RenderedDng => "dng",
            _ => outputPath == null ? null : "jpeg"
        };
        var effectiveTiffCompression = resolvedOutputFormat?.SupportsTiffCompression() == true
            ? tiffCompression
            : TiffCompression.Deflate;
        var effectiveColorSpace = resolvedOutputFormat == null || resolvedOutputFormat.Value.SupportsExportColorSpace()
            ? exportColorSpace
            : ExportColorSpace.Srgb;
        var includeTiffCompression = resolvedOutputFormat == ExportFormat.Tiff || effectiveTiffCompression != TiffCompression.Deflate;
        var includeColorSpace = effectiveColorSpace != ExportColorSpace.Srgb;
        var hasV24OutputOptions = resolvedOutputFormat == ExportFormat.Tiff ||
            includeTiffCompression ||
            includeColorSpace;

        var (csRawDetail, csPayload, csSchemaMin) = ResolveCaptureSharpeningRecipe(settings, isRaster, processingVersion);
        var activeInputProfile = includeInputProfile &&
            !isRaster &&
            ProcessingIdentity.HasRawFrontEndV4(processingVersion) &&
            settings.InputProfile is { IsValid: true } ip &&
            (!ip.IsDcpFile || !string.IsNullOrEmpty(inputProfilePath))
            ? ip
            : null;
        var hasInputProfile = activeInputProfile != null;
        InputProfilePayload? inputProfilePayload = activeInputProfile == null
            ? null
            : new InputProfilePayload(
                Source: activeInputProfile.Source,
                Path: activeInputProfile.IsDcpFile ? inputProfilePath : null,
                Sha256: string.IsNullOrEmpty(activeInputProfile.Sha256) ? null : activeInputProfile.Sha256,
                ProfileName: string.IsNullOrEmpty(activeInputProfile.ProfileName) ? null : activeInputProfile.ProfileName,
                UniqueCameraModel: string.IsNullOrEmpty(activeInputProfile.UniqueCameraModel) ? null : activeInputProfile.UniqueCameraModel,
                DngProfileIndex: activeInputProfile.IsDngEmbedded ? activeInputProfile.DngProfileIndex : null,
                HueSatMap: activeInputProfile.HueSatMap,
                LookTable: activeInputProfile.LookTable,
                ToneCurve: activeInputProfile.ToneCurve);
        var payload = new Payload(
            SchemaVersion: exposureMode == "preview_display" ? 29 : localMasks is { HasRaster: true } ? 28 : Math.Max(csSchemaMin, hasNegativeScan ? 26 : hasInputProfile ? 25 : hasV24OutputOptions ? 24 : hasV22Features ? 22 : hasV21Features ? 21 : hasV14Features ? 20 : curve.HasFreeEndpointX ? 18 : hasV12Features ? 17 : (isRaster ? 5 : 7)),
            X3fMode: isRaster ? null : (hasInputProfile ? "legacy" : (settings.X3fMode == X3fMode.Normal ? "normal-v1" : "legacy")),
            RawDetail: csRawDetail,
            Processing: new ProcessingPayload("rawlab", processingVersion, "standard"),
            Input: new InputPayload(inputPath, isRaster ? "raster" : "raw"),
            Edits: new EditsPayload(
                Exposure: new ExposurePayload(
                    exposureMode,
                    includeSessionState ? settings[Parameter.Exposure] * scale : 0,
                    1),
                WhiteBalance: whiteBalance,
                Look: new LookPayload(
                    includeSessionState ? lutPath : null,
                    includeSessionState && lutPath != null ? Math.Clamp(settings[Parameter.Strength], 0.0, 2.0) : 1),
                Geometry: new GeometryPayload(
                    Crop: new CropPayload(geometry.CropX, geometry.CropY, geometry.CropWidth, geometry.CropHeight),
                    QuarterTurns: geometry.QuarterTurns,
                    FlipHorizontal: geometry.FlipHorizontal,
                    FlipVertical: geometry.FlipVertical,
                    StraightenDegrees: geometry.StraightenDegrees,
                    Perspective: new PerspectivePayload(geometry.PerspectiveHorizontal, geometry.PerspectiveVertical)),
                Tone: new TonePayload(
                    Contrast: includeSessionState ? Math.Clamp(1.0 + (settings[Parameter.Contrast] - 1.0) * scale, 0.0, 2.0) : 1,
                    Saturation: includeSessionState ? Math.Clamp(1.0 + (settings[Parameter.Saturation] - 1.0) * scale, 0.0, 2.0) : 1,
                    Highlights: includeSessionState ? Math.Clamp(settings[Parameter.Highlights] * scale, -1.0, 1.0) : 0,
                    Shadows: includeSessionState ? Math.Clamp(settings[Parameter.Shadows] * scale, -1.0, 1.0) : 0,
                    SCurve: includeSessionState && curve.Mode != ToneCurveMode.Custom
                        ? Math.Clamp(settings[Parameter.ToneCurve] * settings.RefinementScale, -1, 1)
                        : 0,
                    BlackPoint: tone.BlackPoint / 100.0,
                    WhitePoint: tone.WhitePoint / 100.0,
                    Curve: new CurvePayload(
                        Mode: curve.Mode == ToneCurveMode.Custom ? "custom" : "legacy",
                        Points: curve.Points.Select(p => new[] { p.X, p.Y }).ToArray(),
                        Channels: channels,
                        ApplyToLuminosity: curve.ApplyToLuminosity ? true : null,
                        Parametric: curve.Parametric.IsDefault ? null : ToParametricPayload(curve.Parametric))),
                Color: new ColorPayload(
                    Vibrance: tone.Vibrance / 100.0,
                    Calibration: calibration.IsDefault ? null : new CalibrationPayload(
                        calibration.ShadowTint, calibration.RedHue, calibration.RedSaturation,
                        calibration.GreenHue, calibration.GreenSaturation, calibration.BlueHue, calibration.BlueSaturation),
                    PointColor: pointColor.IsDefault ? null : new PointColorRecipePayload(
                        pointColor.Swatches.Select(sw => new PointColorSwatchRecipePayload(
                            sw.SrcHue, sw.SrcSaturation, sw.SrcLuminance,
                            sw.HueShift, sw.SaturationShift, sw.LuminanceShift,
                            sw.Range, sw.HueRange, sw.SatRange, sw.LumRange,
                            sw.Variance, sw.Enabled)).ToArray()),
                    SelectiveColor: selectiveColor.IsDefault ? null : new SelectiveColorRecipePayload(
                        selectiveColor.Method.WireValue(),
                        new SelectiveColorBandsRecipePayload(
                            ToBandPayload(selectiveColor.Bands.Reds),
                            ToBandPayload(selectiveColor.Bands.Yellows),
                            ToBandPayload(selectiveColor.Bands.Greens),
                            ToBandPayload(selectiveColor.Bands.Cyans),
                            ToBandPayload(selectiveColor.Bands.Blues),
                            ToBandPayload(selectiveColor.Bands.Magentas),
                            ToBandPayload(selectiveColor.Bands.Whites),
                            ToBandPayload(selectiveColor.Bands.Neutrals),
                            ToBandPayload(selectiveColor.Bands.Blacks))),
                    Bw: bwMixer.IsDefault ? null : new BwRecipePayload(
                        bwMixer.Enabled,
                        new BwMixerRecipePayload(
                            bwMixer.Mixer.Red, bwMixer.Mixer.Orange, bwMixer.Mixer.Yellow, bwMixer.Mixer.Green,
                            bwMixer.Mixer.Aqua, bwMixer.Mixer.Blue, bwMixer.Mixer.Purple, bwMixer.Mixer.Magenta))),
                ColorGrading: new ColorGradingPayload(
                    Shadows: ToWheelPayload(grading.Shadows),
                    Midtones: ToWheelPayload(grading.Midtones),
                    Highlights: ToWheelPayload(grading.Highlights),
                    Global: grading.Global.IsDefault ? null : ToWheelPayload(grading.Global),
                    Blending: grading.Blending == 50.0 ? null : grading.Blending,
                    Balance: grading.Balance == 0.0 ? null : grading.Balance),
                Detail: new DetailPayload(
                    Sharpening: includeSessionState ? Math.Clamp(settings[Parameter.Sharpening], 0.0, 2.0) : 0,
                    LuminanceV2: sharpenV2.IsDefault ? null : sharpenV2.LuminanceV2,
                    SharpeningRadius: sharpenV2.IsDefault ? null : sharpenV2.Radius,
                    SharpeningDetail: sharpenV2.IsDefault ? null : sharpenV2.Detail,
                    SharpeningMasking: sharpenV2.IsDefault ? null : sharpenV2.Masking),
                Hsl: new HslPayload(
                    Hue: hslValues.Take(8).ToArray(),
                    Saturation: hslValues.Skip(8).Take(8).ToArray(),
                    Lightness: hslValues.Skip(16).Take(8).ToArray()),
                Effects: new EffectsPayload(
                    VignetteAmount: effects.VignetteAmount,
                    VignetteMidpoint: effects.VignetteMidpoint,
                    VignetteRoundness: effects.VignetteRoundness,
                    VignetteFeather: effects.VignetteFeather,
                    VignetteHighlights: effects.VignetteHighlights,
                    GrainAmount: effects.GrainAmount,
                    GrainSize: effects.GrainSize,
                    GrainRoughness: effects.GrainRoughness,
                    Clarity: atmosphere.Clarity / 100.0,
                    Dehaze: atmosphere.Dehaze / 100.0,
                    Texture: atmosphere.Texture != 0 ? atmosphere.Texture / 100.0 : null,
                    GrainToneCurve: effects.GrainToneCurve != GrainToneCurve.Legacy ? effects.GrainToneCurve.WireValue() : null,
                    GrainFormatPreset: effects.GrainFormatPreset != GrainFormatPreset.Custom ? effects.GrainFormatPreset.WireValue() : null,
                    Halation: hasHalation ? new HalationRecipePayload(
                        filmOptics.HalationAmount, filmOptics.HalationThreshold, filmOptics.HalationRadius, filmOptics.HalationHue) : null,
                    Bloom: hasBloom ? new BloomRecipePayload(
                        filmOptics.BloomAmount, filmOptics.BloomThreshold, filmOptics.BloomRadius) : null),
                Denoise: new DenoisePayload(
                    RawLevel: 0,
                    ChromaMode: includeDenoise ? settings.DisplayChromaDenoise : 0,
                    Wavelet: includeDenoise
                        ? new WaveletPayload(denoise.Enabled, denoise.Luma, denoise.Chroma, denoise.Coarse)
                        : null,
                    AiDenoiseMode: includeSessionState && !isRaster && string.Equals(settings.AIDenoiseMode, "quality", StringComparison.Ordinal)
                        ? settings.AIDenoiseMode
                        : null),
                LensCorrection: new LensCorrectionPayload(
                    Distortion: settings.Lens.Distortion,
                    Tca: settings.Lens.Tca,
                    Vignetting: settings.Lens.Vignetting,
                    AutoCrop: settings.Lens.AutoCrop,
                    ProfileId: profileId,
                    DefringePurpleAmount: settings.Lens.HasDefringeSettings ? settings.Lens.DefringePurpleAmount : null,
                    DefringePurpleHue: settings.Lens.HasDefringeSettings ? settings.Lens.DefringePurpleHue : null,
                    DefringeGreenAmount: settings.Lens.HasDefringeSettings ? settings.Lens.DefringeGreenAmount : null,
                    DefringeGreenHue: settings.Lens.HasDefringeSettings ? settings.Lens.DefringeGreenHue : null),
                MasterRecipe: masterRecipe,
                AiDenoiseBlend: aiDenoiseBlend,
                OpticalDiffusion: opticalDiffusionElement,
                FilmEmulsion: filmEmulsionElement,
                LocalMasks: localMasks,
                SpotHeal: spotHeal,
                InputProfile: inputProfilePayload, CaptureSharpening: csPayload),
            Output: outputSharpening == OutputSharpening.Off && outputPath == null && outputFormatWire == null && !includeTiffCompression && !includeColorSpace
                ? null
                : new OutputPayload(
                    outputPath,
                    outputFormatWire,
                    null,
                    outputSharpening == OutputSharpening.Off ? null : outputSharpening.WireValue(),
                    includeTiffCompression ? effectiveTiffCompression.WireValue() : null,
                    includeColorSpace ? effectiveColorSpace.WireValue() : null));

        return JsonSerializer.Serialize(payload, SerializerOptions);
    }

    private static (string? RawDetail, JsonElement? CaptureSharpening, int MinSchema) ResolveCaptureSharpeningRecipe(
        Adjustments settings,
        bool isRaster,
        int processingVersion)
    {
        if (isRaster || !ProcessingIdentity.HasRawFrontEndV4(processingVersion)) return (null, null, 0);
        var effective = CaptureSharpeningSettings.ResolveEffective(settings.RawDetail, settings.CaptureSharpening);
        effective.Validate();
        if (effective.IsLegacyV4Default) return (null, null, 0);
        if (effective.IsLegacyV4SimpleOff) return ("off", null, 23);
        return (null, effective.ToCanonicalJsonElement(), 27);
    }

    private static JsonElement? ParseEnabledAnalogJson(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw)) return null;
        using var doc = JsonDocument.Parse(raw);
        if (doc.RootElement.ValueKind != JsonValueKind.Object) return null;
        if (!doc.RootElement.TryGetProperty("enabled", out var enabled) || enabled.ValueKind != JsonValueKind.True)
            return null;
        return doc.RootElement.Clone();
    }

    private static WheelPayload ToWheelPayload(ColorGradingWheel w) =>
        new(w.Hue, w.Saturation, w.Luminance == 0.0 ? null : w.Luminance);

    private static CurveParametricPayload ToParametricPayload(ToneCurveParametric p) =>
        new(p.Highlights, p.Lights, p.Darks, p.Shadows, p.SplitShadow, p.SplitMidtone, p.SplitHighlight);

    private static SelectiveColorBandRecipePayload ToBandPayload(SelectiveColorBand b) =>
        new(b.Cyan, b.Magenta, b.Yellow, b.Black);

    private static CurveShapePayload ToCurveShapePayload(ToneCurveShape shape) =>
        new(shape.Mode == ToneCurveMode.Custom ? "custom" : "legacy",
            shape.Points.Select(p => new[] { p.X, p.Y }).ToArray());

    private sealed record Payload(
        [property: JsonPropertyName("schema_version")] int SchemaVersion,
        [property: JsonPropertyName("x3f_mode")] string? X3fMode,
        [property: JsonPropertyName("raw_detail")] string? RawDetail,
        [property: JsonPropertyName("processing")] ProcessingPayload Processing,
        [property: JsonPropertyName("input")] InputPayload Input,
        [property: JsonPropertyName("edits")] EditsPayload Edits,
        [property: JsonPropertyName("output")] OutputPayload? Output);

    private sealed record ProcessingPayload(
        [property: JsonPropertyName("family")] string Family,
        [property: JsonPropertyName("version")] int Version,
        [property: JsonPropertyName("quality")] string Quality);

    private sealed record InputPayload(
        [property: JsonPropertyName("path")] string? Path,
        [property: JsonPropertyName("type")] string Type);

    private sealed record OutputPayload(
        [property: JsonPropertyName("path")] string? Path,
        [property: JsonPropertyName("format")] string? Format,
        [property: JsonPropertyName("size")] SizePayload? Size,
        [property: JsonPropertyName("output_sharpening")] string? OutputSharpening,
        [property: JsonPropertyName("tiff_compression")] string? TiffCompression,
        [property: JsonPropertyName("color_space")] string? ColorSpace);

    private sealed record SizePayload(
        [property: JsonPropertyName("mode")] string Mode);

    private sealed record EditsPayload(
        [property: JsonPropertyName("exposure")] ExposurePayload Exposure,
        [property: JsonPropertyName("white_balance")] WhiteBalancePayload WhiteBalance,
        [property: JsonPropertyName("look")] LookPayload Look,
        [property: JsonPropertyName("geometry")] GeometryPayload? Geometry,
        [property: JsonPropertyName("tone")] TonePayload? Tone,
        [property: JsonPropertyName("color")] ColorPayload? Color,
        [property: JsonPropertyName("color_grading")] ColorGradingPayload? ColorGrading,
        [property: JsonPropertyName("detail")] DetailPayload Detail,
        [property: JsonPropertyName("hsl")] HslPayload? Hsl,
        [property: JsonPropertyName("effects")] EffectsPayload? Effects,
        [property: JsonPropertyName("denoise")] DenoisePayload? Denoise,
        [property: JsonPropertyName("lens_correction")] LensCorrectionPayload? LensCorrection,
        [property: JsonPropertyName("master_recipe")] MasterRecipePayload? MasterRecipe = null,
        [property: JsonPropertyName("ai_denoise_blend")] double? AiDenoiseBlend = null,
        [property: JsonPropertyName("optical_diffusion")] JsonElement? OpticalDiffusion = null,
        [property: JsonPropertyName("film_emulsion")] JsonElement? FilmEmulsion = null,
        [property: JsonPropertyName("local_masks"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] LocalMaskStackSettings? LocalMasks = null,
        [property: JsonPropertyName("spot_heal"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] SpotHealSettings? SpotHeal = null,
        [property: JsonPropertyName("input_profile"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] InputProfilePayload? InputProfile = null,
        [property: JsonPropertyName("capture_sharpening"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] JsonElement? CaptureSharpening = null);

    private sealed record InputProfilePayload(
        [property: JsonPropertyName("source")] string Source,
        [property: JsonPropertyName("path"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] string? Path,
        [property: JsonPropertyName("sha256"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] string? Sha256,
        [property: JsonPropertyName("profile_name"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] string? ProfileName,
        [property: JsonPropertyName("unique_camera_model"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] string? UniqueCameraModel,
        [property: JsonPropertyName("dng_profile_index"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] int? DngProfileIndex,
        [property: JsonPropertyName("hue_sat_map")] bool HueSatMap,
        [property: JsonPropertyName("look_table")] bool LookTable,
        [property: JsonPropertyName("tone_curve")] bool ToneCurve);

    private sealed record MasterRecipePayload(
        [property: JsonPropertyName("active")] bool Active,
        [property: JsonPropertyName("strength")] double Strength,
        [property: JsonPropertyName("custom_wb")] bool CustomWb,
        [property: JsonPropertyName("temperature_kelvin")] double TemperatureKelvin,
        [property: JsonPropertyName("tint")] double Tint,
        [property: JsonPropertyName("uncalibrated_fallback")] string UncalibratedFallback);

    private sealed record ExposurePayload(
        [property: JsonPropertyName("mode")] string Mode,
        [property: JsonPropertyName("ev")] double Ev,
        [property: JsonPropertyName("brightness")] double Brightness);

    private sealed record WhiteBalancePayload(
        [property: JsonPropertyName("mode")] string Mode,
        [property: JsonPropertyName("temperature_kelvin")] double? TemperatureKelvin = null,
        [property: JsonPropertyName("tint")] double? Tint = null,
        [property: JsonPropertyName("relative_temperature")] double? RelativeTemperature = null,
        [property: JsonPropertyName("relative_tint")] double? RelativeTint = null);

    private sealed record LookPayload(
        [property: JsonPropertyName("path"), JsonIgnore(Condition = JsonIgnoreCondition.Never)] string? Path,
        [property: JsonPropertyName("strength")] double Strength);

    private sealed record GeometryPayload(
        [property: JsonPropertyName("crop")] CropPayload Crop,
        [property: JsonPropertyName("quarter_turns")] int QuarterTurns,
        [property: JsonPropertyName("flip_horizontal")] bool FlipHorizontal,
        [property: JsonPropertyName("flip_vertical")] bool FlipVertical,
        [property: JsonPropertyName("straighten_degrees")] double StraightenDegrees,
        [property: JsonPropertyName("perspective")] PerspectivePayload Perspective);

    private sealed record CropPayload(
        [property: JsonPropertyName("x")] double X,
        [property: JsonPropertyName("y")] double Y,
        [property: JsonPropertyName("width")] double Width,
        [property: JsonPropertyName("height")] double Height);

    private sealed record PerspectivePayload(
        [property: JsonPropertyName("horizontal")] double Horizontal,
        [property: JsonPropertyName("vertical")] double Vertical);

    private sealed record TonePayload(
        [property: JsonPropertyName("contrast")] double Contrast,
        [property: JsonPropertyName("saturation")] double Saturation,
        [property: JsonPropertyName("highlights")] double Highlights,
        [property: JsonPropertyName("shadows")] double Shadows,
        [property: JsonPropertyName("s_curve")] double SCurve,
        [property: JsonPropertyName("black_point")] double BlackPoint,
        [property: JsonPropertyName("white_point")] double WhitePoint,
        [property: JsonPropertyName("curve")] CurvePayload Curve);

    private sealed record CurveShapePayload(
        [property: JsonPropertyName("mode")] string Mode,
        [property: JsonPropertyName("points")] double[][] Points);

    private sealed record CurveChannelsPayload(
        [property: JsonPropertyName("red")] CurveShapePayload Red,
        [property: JsonPropertyName("green")] CurveShapePayload Green,
        [property: JsonPropertyName("blue")] CurveShapePayload Blue);

    private sealed record CurveParametricPayload(
        [property: JsonPropertyName("highlights")] double Highlights,
        [property: JsonPropertyName("lights")] double Lights,
        [property: JsonPropertyName("darks")] double Darks,
        [property: JsonPropertyName("shadows")] double Shadows,
        [property: JsonPropertyName("split_shadow")] double SplitShadow,
        [property: JsonPropertyName("split_midtone")] double SplitMidtone,
        [property: JsonPropertyName("split_highlight")] double SplitHighlight);

    private sealed record CurvePayload(
        [property: JsonPropertyName("mode")] string Mode,
        [property: JsonPropertyName("points")] double[][] Points,
        [property: JsonPropertyName("channels")] CurveChannelsPayload? Channels,
        [property: JsonPropertyName("apply_to_luminosity")] bool? ApplyToLuminosity,
        [property: JsonPropertyName("parametric")] CurveParametricPayload? Parametric);

    private sealed record ColorPayload(
        [property: JsonPropertyName("vibrance")] double Vibrance,
        [property: JsonPropertyName("calibration")] CalibrationPayload? Calibration = null,
        [property: JsonPropertyName("point_color")] PointColorRecipePayload? PointColor = null,
        [property: JsonPropertyName("selective_color")] SelectiveColorRecipePayload? SelectiveColor = null,
        [property: JsonPropertyName("bw")] BwRecipePayload? Bw = null);

    private sealed record CalibrationPayload(
        [property: JsonPropertyName("shadow_tint")] double ShadowTint,
        [property: JsonPropertyName("red_hue")] double RedHue,
        [property: JsonPropertyName("red_saturation")] double RedSaturation,
        [property: JsonPropertyName("green_hue")] double GreenHue,
        [property: JsonPropertyName("green_saturation")] double GreenSaturation,
        [property: JsonPropertyName("blue_hue")] double BlueHue,
        [property: JsonPropertyName("blue_saturation")] double BlueSaturation);

    private sealed record PointColorRecipePayload(
        [property: JsonPropertyName("swatches")] PointColorSwatchRecipePayload[] Swatches);

    private sealed record PointColorSwatchRecipePayload(
        [property: JsonPropertyName("src_hue")] double SrcHue,
        [property: JsonPropertyName("src_saturation")] double SrcSaturation,
        [property: JsonPropertyName("src_luminance")] double SrcLuminance,
        [property: JsonPropertyName("hue_shift")] double HueShift,
        [property: JsonPropertyName("saturation_shift")] double SaturationShift,
        [property: JsonPropertyName("luminance_shift")] double LuminanceShift,
        [property: JsonPropertyName("range")] double Range,
        [property: JsonPropertyName("hue_range")] double HueRange,
        [property: JsonPropertyName("sat_range")] double SatRange,
        [property: JsonPropertyName("lum_range")] double LumRange,
        [property: JsonPropertyName("variance")] double Variance,
        [property: JsonPropertyName("enabled")] bool Enabled);

    private sealed record SelectiveColorRecipePayload(
        [property: JsonPropertyName("method")] string Method,
        [property: JsonPropertyName("bands")] SelectiveColorBandsRecipePayload Bands);

    private sealed record SelectiveColorBandsRecipePayload(
        [property: JsonPropertyName("reds")] SelectiveColorBandRecipePayload Reds,
        [property: JsonPropertyName("yellows")] SelectiveColorBandRecipePayload Yellows,
        [property: JsonPropertyName("greens")] SelectiveColorBandRecipePayload Greens,
        [property: JsonPropertyName("cyans")] SelectiveColorBandRecipePayload Cyans,
        [property: JsonPropertyName("blues")] SelectiveColorBandRecipePayload Blues,
        [property: JsonPropertyName("magentas")] SelectiveColorBandRecipePayload Magentas,
        [property: JsonPropertyName("whites")] SelectiveColorBandRecipePayload Whites,
        [property: JsonPropertyName("neutrals")] SelectiveColorBandRecipePayload Neutrals,
        [property: JsonPropertyName("blacks")] SelectiveColorBandRecipePayload Blacks);

    private sealed record SelectiveColorBandRecipePayload(
        [property: JsonPropertyName("cyan")] double Cyan,
        [property: JsonPropertyName("magenta")] double Magenta,
        [property: JsonPropertyName("yellow")] double Yellow,
        [property: JsonPropertyName("black")] double Black);

    private sealed record BwRecipePayload(
        [property: JsonPropertyName("enabled")] bool Enabled,
        [property: JsonPropertyName("mixer")] BwMixerRecipePayload Mixer);

    private sealed record BwMixerRecipePayload(
        [property: JsonPropertyName("red")] double Red,
        [property: JsonPropertyName("orange")] double Orange,
        [property: JsonPropertyName("yellow")] double Yellow,
        [property: JsonPropertyName("green")] double Green,
        [property: JsonPropertyName("aqua")] double Aqua,
        [property: JsonPropertyName("blue")] double Blue,
        [property: JsonPropertyName("purple")] double Purple,
        [property: JsonPropertyName("magenta")] double Magenta);

    private sealed record WheelPayload(
        [property: JsonPropertyName("hue")] double Hue,
        [property: JsonPropertyName("saturation")] double Saturation,
        [property: JsonPropertyName("luminance")] double? Luminance);

    private sealed record ColorGradingPayload(
        [property: JsonPropertyName("shadows")] WheelPayload Shadows,
        [property: JsonPropertyName("midtones")] WheelPayload Midtones,
        [property: JsonPropertyName("highlights")] WheelPayload Highlights,
        [property: JsonPropertyName("global")] WheelPayload? Global,
        [property: JsonPropertyName("blending")] double? Blending,
        [property: JsonPropertyName("balance")] double? Balance);

    private sealed record DetailPayload(
        [property: JsonPropertyName("sharpening")] double Sharpening,
        [property: JsonPropertyName("luminance_v2")] bool? LuminanceV2 = null,
        [property: JsonPropertyName("sharpening_radius")] double? SharpeningRadius = null,
        [property: JsonPropertyName("sharpening_detail")] double? SharpeningDetail = null,
        [property: JsonPropertyName("sharpening_masking")] double? SharpeningMasking = null);

    private sealed record HslPayload(
        [property: JsonPropertyName("hue")] double[] Hue,
        [property: JsonPropertyName("saturation")] double[] Saturation,
        [property: JsonPropertyName("lightness")] double[] Lightness);

    private sealed record HalationRecipePayload(
        [property: JsonPropertyName("amount")] double Amount,
        [property: JsonPropertyName("threshold")] double Threshold,
        [property: JsonPropertyName("radius")] double Radius,
        [property: JsonPropertyName("hue")] double Hue);

    private sealed record BloomRecipePayload(
        [property: JsonPropertyName("amount")] double Amount,
        [property: JsonPropertyName("threshold")] double Threshold,
        [property: JsonPropertyName("radius")] double Radius);

    private sealed record EffectsPayload(
        [property: JsonPropertyName("vignette_amount")] double VignetteAmount,
        [property: JsonPropertyName("vignette_midpoint")] double VignetteMidpoint,
        [property: JsonPropertyName("vignette_roundness")] double VignetteRoundness,
        [property: JsonPropertyName("vignette_feather")] double VignetteFeather,
        [property: JsonPropertyName("vignette_highlights")] double VignetteHighlights,
        [property: JsonPropertyName("grain_amount")] double GrainAmount,
        [property: JsonPropertyName("grain_size")] double GrainSize,
        [property: JsonPropertyName("grain_roughness")] double GrainRoughness,
        [property: JsonPropertyName("clarity")] double Clarity,
        [property: JsonPropertyName("dehaze")] double Dehaze,
        [property: JsonPropertyName("texture")] double? Texture = null,
        [property: JsonPropertyName("grain_tone_curve")] string? GrainToneCurve = null,
        [property: JsonPropertyName("grain_format_preset")] string? GrainFormatPreset = null,
        [property: JsonPropertyName("halation")] HalationRecipePayload? Halation = null,
        [property: JsonPropertyName("bloom")] BloomRecipePayload? Bloom = null);

    private sealed record WaveletPayload(
        [property: JsonPropertyName("enabled")] bool Enabled,
        [property: JsonPropertyName("luma")] double Luma,
        [property: JsonPropertyName("chroma")] double Chroma,
        [property: JsonPropertyName("coarse")] double Coarse);

    private sealed record DenoisePayload(
        [property: JsonPropertyName("raw_level")] int RawLevel,
        [property: JsonPropertyName("chroma_mode")] int ChromaMode,
        [property: JsonPropertyName("wavelet")] WaveletPayload? Wavelet,
        [property: JsonPropertyName("ai_denoise_mode")] string? AiDenoiseMode = null);

    private sealed record LensCorrectionPayload(
        [property: JsonPropertyName("distortion")] bool Distortion,
        [property: JsonPropertyName("tca")] bool Tca,
        [property: JsonPropertyName("vignetting")] bool Vignetting,
        [property: JsonPropertyName("auto_crop")] bool AutoCrop,
        [property: JsonPropertyName("profile_id")] string? ProfileId,
        [property: JsonPropertyName("defringe_purple_amount")] double? DefringePurpleAmount = null,
        [property: JsonPropertyName("defringe_purple_hue")] double? DefringePurpleHue = null,
        [property: JsonPropertyName("defringe_green_amount")] double? DefringeGreenAmount = null,
        [property: JsonPropertyName("defringe_green_hue")] double? DefringeGreenHue = null);
}
