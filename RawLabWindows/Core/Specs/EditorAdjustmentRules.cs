using System.Globalization;

namespace RawLab.Windows;

public enum EditorAdjustmentGroup { Looks, Light, Color, Effects, Detail, Geometry, HdrRendition }
public enum EditorAdjustmentTool { Film, MasterRecipe, Strength, Exposure, Highlights, Shadows, Contrast, ToneCurve, WhiteBalance, Saturation, Hsl, Vignette, Grain, Denoise, Sharpening, Geometry, Lens, BlackPoint, WhitePoint, Vibrance, ColorGrading, Clarity, Dehaze, Texture, HdrPeakLimit, HdrSdrExposure, HdrSdrContrast, HdrSdrSaturation, PointColor, SelectiveColor, BwMixer, CameraCalibration, Halation, Bloom }
public enum EditorResetKind { Group, HslChannel, AllHsl, All, Tool, GradingZone, GradingGlobal, AllGrading, LocalMasks, SpotHeal }
public sealed record EditorResetScope(EditorResetKind Kind, EditorAdjustmentGroup Group = EditorAdjustmentGroup.Looks, int Channel = 0, EditorAdjustmentTool Tool = EditorAdjustmentTool.Film, ColorGradingZone Zone = ColorGradingZone.Shadows);
public enum EditorResetStatus { Ready, NoChange, Invalid, Blocked }
public sealed record EditorResetCandidate(EditorResetStatus Status, SavedEdit? Candidate = null,
    bool RequiresConfirmation = false, string? Reason = null, IReadOnlyList<string>? MaterializedFields = null);

public static class EditorAdjustmentRules
{
    private static readonly IReadOnlyList<EditorAdjustmentTool>[] GroupTools = [
        Array.AsReadOnly(new[] { EditorAdjustmentTool.Film, EditorAdjustmentTool.MasterRecipe, EditorAdjustmentTool.Strength }),
        Array.AsReadOnly(new[] { EditorAdjustmentTool.Exposure, EditorAdjustmentTool.Highlights, EditorAdjustmentTool.Shadows, EditorAdjustmentTool.BlackPoint, EditorAdjustmentTool.WhitePoint, EditorAdjustmentTool.Contrast, EditorAdjustmentTool.ToneCurve }),
        Array.AsReadOnly(new[] { EditorAdjustmentTool.WhiteBalance, EditorAdjustmentTool.Saturation, EditorAdjustmentTool.Vibrance, EditorAdjustmentTool.Hsl, EditorAdjustmentTool.PointColor, EditorAdjustmentTool.SelectiveColor, EditorAdjustmentTool.BwMixer, EditorAdjustmentTool.ColorGrading, EditorAdjustmentTool.CameraCalibration }),
        Array.AsReadOnly(new[] { EditorAdjustmentTool.Clarity, EditorAdjustmentTool.Dehaze, EditorAdjustmentTool.Texture, EditorAdjustmentTool.Vignette, EditorAdjustmentTool.Grain, EditorAdjustmentTool.Halation, EditorAdjustmentTool.Bloom }),
        Array.AsReadOnly(new[] { EditorAdjustmentTool.Denoise, EditorAdjustmentTool.Sharpening }),
        Array.AsReadOnly(new[] { EditorAdjustmentTool.Geometry, EditorAdjustmentTool.Lens }),
        Array.AsReadOnly(new[] { EditorAdjustmentTool.HdrPeakLimit, EditorAdjustmentTool.HdrSdrExposure, EditorAdjustmentTool.HdrSdrContrast, EditorAdjustmentTool.HdrSdrSaturation })
    ];
    public static bool IsGroupVisible(EditorAdjustmentGroup group, bool isHDREditing) =>
        group != EditorAdjustmentGroup.HdrRendition || isHDREditing;
    public static IReadOnlyList<EditorAdjustmentGroup> VisibleGroups(bool isHDREditing) =>
        Enum.GetValues<EditorAdjustmentGroup>().Where(group => IsGroupVisible(group, isHDREditing)).ToArray();
    public static EditorAdjustmentTool NormalizeTool(EditorAdjustmentTool tool, bool isHDREditing) =>
        !isHDREditing && GroupFor(tool) == EditorAdjustmentGroup.HdrRendition ? EditorAdjustmentTool.Exposure : tool;
    public static IReadOnlyList<EditorAdjustmentTool> Tools(EditorAdjustmentGroup group) =>
        Enum.IsDefined(group) ? GroupTools[(int)group] : throw new ArgumentOutOfRangeException(nameof(group));
    public static EditorAdjustmentGroup GroupFor(EditorAdjustmentTool tool)
    {
        foreach (var group in Enum.GetValues<EditorAdjustmentGroup>())
            if (Tools(group).Contains(tool)) return group;
        throw new ArgumentOutOfRangeException(nameof(tool));
    }
    public static string Id(EditorAdjustmentGroup group) => group switch {
        EditorAdjustmentGroup.Looks => "looks", EditorAdjustmentGroup.Light => "light",
        EditorAdjustmentGroup.Color => "color", EditorAdjustmentGroup.Effects => "effects",
        EditorAdjustmentGroup.Detail => "detail", EditorAdjustmentGroup.Geometry => "geometry",
        EditorAdjustmentGroup.HdrRendition => "hdrRendition",
        _ => throw new ArgumentOutOfRangeException(nameof(group))
    };
    public static EditorAdjustmentTool DefaultTool(EditorAdjustmentGroup group) => Tools(group)[0];
    public static string Title(EditorAdjustmentGroup group) => group switch {
        EditorAdjustmentGroup.Looks => "外观", EditorAdjustmentGroup.Light => "光线",
        EditorAdjustmentGroup.Color => "颜色", EditorAdjustmentGroup.Effects => "效果",
        EditorAdjustmentGroup.Detail => "细节", EditorAdjustmentGroup.Geometry => "几何与镜头",
        EditorAdjustmentGroup.HdrRendition => "HDR 输出与 SDR 底图",
        _ => throw new ArgumentOutOfRangeException(nameof(group))
    };
    public static string Title(EditorAdjustmentTool tool) => tool switch {
        EditorAdjustmentTool.Film => "胶片", EditorAdjustmentTool.MasterRecipe => "大师配方",
        EditorAdjustmentTool.ColorGrading => "颜色分级",
        EditorAdjustmentTool.Clarity => "清晰度", EditorAdjustmentTool.Dehaze => "去朦胧", EditorAdjustmentTool.Texture => "纹理",
        EditorAdjustmentTool.ToneCurve => "曲线",
        EditorAdjustmentTool.WhiteBalance => "白平衡", EditorAdjustmentTool.Hsl => "HSL",
        EditorAdjustmentTool.PointColor => "点颜色", EditorAdjustmentTool.SelectiveColor => "可选颜色",
        EditorAdjustmentTool.BwMixer => "黑白", EditorAdjustmentTool.CameraCalibration => "相机校准",
        EditorAdjustmentTool.Vignette => "暗角", EditorAdjustmentTool.Grain => "颗粒",
        EditorAdjustmentTool.Halation => "光晕", EditorAdjustmentTool.Bloom => "柔光",
        EditorAdjustmentTool.Denoise => "降噪", EditorAdjustmentTool.Geometry => "几何",
        EditorAdjustmentTool.BlackPoint => "黑场", EditorAdjustmentTool.WhitePoint => "白场", EditorAdjustmentTool.Vibrance => "鲜艳度",
        EditorAdjustmentTool.HdrPeakLimit => "HDR 亮度上限", EditorAdjustmentTool.HdrSdrExposure => "SDR 底图曝光",
        EditorAdjustmentTool.HdrSdrContrast => "SDR 底图对比度", EditorAdjustmentTool.HdrSdrSaturation => "SDR 底图饱和度",
        EditorAdjustmentTool.Lens => "镜头", _ => ParameterSpec.All[(int)ParameterFor(tool)].Title
    };
    public static HDRRenditionParameter? HdrRenditionParameterFor(EditorAdjustmentTool tool) => tool switch {
        EditorAdjustmentTool.HdrPeakLimit => HDRRenditionParameter.PeakLimitEV,
        EditorAdjustmentTool.HdrSdrExposure => HDRRenditionParameter.SdrExposureEV,
        EditorAdjustmentTool.HdrSdrContrast => HDRRenditionParameter.SdrContrast,
        EditorAdjustmentTool.HdrSdrSaturation => HDRRenditionParameter.SdrSaturation,
        _ => null
    };
    public static EditorAdjustmentTool ToolFor(HDRRenditionParameter parameter) => parameter switch {
        HDRRenditionParameter.PeakLimitEV => EditorAdjustmentTool.HdrPeakLimit,
        HDRRenditionParameter.SdrExposureEV => EditorAdjustmentTool.HdrSdrExposure,
        HDRRenditionParameter.SdrContrast => EditorAdjustmentTool.HdrSdrContrast,
        HDRRenditionParameter.SdrSaturation => EditorAdjustmentTool.HdrSdrSaturation,
        _ => throw new ArgumentOutOfRangeException(nameof(parameter))
    };
    public static AtmosphereParameter? AtmosphereParameterFor(EditorAdjustmentTool tool) => tool switch {
        EditorAdjustmentTool.Clarity => AtmosphereParameter.Clarity, EditorAdjustmentTool.Dehaze => AtmosphereParameter.Dehaze, EditorAdjustmentTool.Texture => AtmosphereParameter.Texture, _ => null
    };
    public static EditorAdjustmentTool ToolFor(AtmosphereParameter parameter) => parameter switch {
        AtmosphereParameter.Clarity => EditorAdjustmentTool.Clarity, AtmosphereParameter.Dehaze => EditorAdjustmentTool.Dehaze,
        AtmosphereParameter.Texture => EditorAdjustmentTool.Texture,
        _ => throw new ArgumentOutOfRangeException(nameof(parameter))
    };
    public static ToneControlParameter? ToneParameterFor(EditorAdjustmentTool tool) => tool switch {
        EditorAdjustmentTool.BlackPoint => ToneControlParameter.BlackPoint,
        EditorAdjustmentTool.WhitePoint => ToneControlParameter.WhitePoint,
        EditorAdjustmentTool.Vibrance => ToneControlParameter.Vibrance, _ => null
    };
    public static EditorAdjustmentTool ToolFor(ToneControlParameter parameter) => parameter switch {
        ToneControlParameter.BlackPoint => EditorAdjustmentTool.BlackPoint,
        ToneControlParameter.WhitePoint => EditorAdjustmentTool.WhitePoint,
        ToneControlParameter.Vibrance => EditorAdjustmentTool.Vibrance,
        _ => throw new ArgumentOutOfRangeException(nameof(parameter))
    };
    public static Parameter ParameterFor(EditorAdjustmentTool tool) => tool switch {
        EditorAdjustmentTool.Strength => Parameter.Strength, EditorAdjustmentTool.Exposure => Parameter.Exposure,
        EditorAdjustmentTool.Highlights => Parameter.Highlights, EditorAdjustmentTool.Shadows => Parameter.Shadows,
        EditorAdjustmentTool.Contrast => Parameter.Contrast, EditorAdjustmentTool.ToneCurve => Parameter.ToneCurve,
        EditorAdjustmentTool.Saturation => Parameter.Saturation, EditorAdjustmentTool.Sharpening => Parameter.Sharpening,
        _ => throw new ArgumentOutOfRangeException(nameof(tool))
    };
    public static bool IsModified(EditorResetScope scope, SavedEdit edit, bool? analogAvailable = null, CaptureSharpeningSettings? baselineCaptureSharpening = null)
    {
        Validate(scope, edit);
        if (edit.Settings.HDR is { Mode: HDRMode.Hdr }) return ResetHDR(scope, edit.Identity.Path, edit.Settings, baselineCaptureSharpening) != edit.Settings;
        return !SameScope(scope, edit, Defaults(edit, baselineCaptureSharpening), analogAvailable ?? AnalogBridge.IsAvailable, baselineCaptureSharpening);
    }
    private static bool RequiresConfirmationFor(EditorResetScope scope, int materializedCount = 0) =>
        scope.Kind is EditorResetKind.All or EditorResetKind.AllHsl or EditorResetKind.AllGrading or EditorResetKind.Group ||
        scope.Kind == EditorResetKind.Tool && scope.Tool is (EditorAdjustmentTool.Hsl or EditorAdjustmentTool.ColorGrading) ||
        materializedCount > 0;
    public static EditorResetCandidate PrepareReset(EditorResetScope scope, SavedEdit edit, bool? analogAvailable = null, CaptureSharpeningSettings? baselineCaptureSharpening = null)
    {
        var analog = analogAvailable ?? AnalogBridge.IsAvailable;
        try { Validate(scope, edit); }
        catch (Exception error) when (error is ArgumentException or System.IO.InvalidDataException or NullReferenceException) {
            return new(EditorResetStatus.Invalid, Reason: error.Message);
        }
        if (edit.Settings.HDR is { Mode: HDRMode.Hdr })
        {
            var reset = ResetHDR(scope, edit.Identity.Path, edit.Settings, baselineCaptureSharpening);
            if (reset == edit.Settings) return new(EditorResetStatus.NoChange);
            return new(EditorResetStatus.Ready, new SavedEdit(edit.Identity, reset.Copy(), edit.Look),
                RequiresConfirmationFor(scope));
        }
        if (edit.Settings.MasterRecipeID is {} recipe && MasterRecipe.Find(recipe) == null)
            return new(EditorResetStatus.Blocked, Reason: "Unknown master recipe.");
        var defaults = Defaults(edit, baselineCaptureSharpening);
        if (SameScope(scope, edit, defaults, analog, baselineCaptureSharpening)) return new(EditorResetStatus.NoChange);
        var source = edit.Settings.Normalized().Copy();
        var candidate = source.Copy();
        var look = edit.Look;
        var detached = false;
        if (scope.Kind == EditorResetKind.All) { candidate = defaults.Settings.Copy(); look = null; }
        else if (scope.Kind == EditorResetKind.AllGrading) candidate = candidate with { ColorGrading = null };
        else if (scope.Kind == EditorResetKind.LocalMasks) candidate = candidate with { LocalMasks = null };
        else if (scope.Kind == EditorResetKind.SpotHeal) candidate = candidate with { SpotHeal = null };
        else if (scope.Kind == EditorResetKind.GradingGlobal) candidate = candidate with { ColorGrading = (candidate.ColorGrading ?? new()) with { Global = new() } };
        else if (scope.Kind == EditorResetKind.GradingZone) candidate = candidate with { ColorGrading = (candidate.ColorGrading ?? new()).With(scope.Zone, new()) };
        else if (scope.Kind == EditorResetKind.AllHsl) candidate = candidate with { Hsl = new() };
        else if (scope.Kind == EditorResetKind.HslChannel) {
            var hsl = candidate.Hsl ?? new();
            for (var axis = 0; axis < 3; axis++) hsl = hsl.WithValue(axis, scope.Channel, 0);
            candidate = candidate with { Hsl = hsl };
        }
        else if (scope.Kind == EditorResetKind.Tool && scope.Tool is not (EditorAdjustmentTool.Film or EditorAdjustmentTool.MasterRecipe))
            candidate = ResetTool(scope.Tool, candidate, defaults.Settings);
        else if (scope.Kind == EditorResetKind.Tool || scope.Group == EditorAdjustmentGroup.Looks) {
            var wasLegacyRecipe = source.IsLegacyMasterRecipeActive;
            if (source.MasterRecipeID != null) {
                var state = source.Restore();
                try { state.ClearMasterRecipe(PhotoInput.IsRaw(edit.Identity.Path)); }
                catch (Exception error) when (error is ArgumentException or System.IO.InvalidDataException) {
                    return new(EditorResetStatus.Blocked, Reason: error.Message);
                }
                candidate = state.Capture();
                detached = wasLegacyRecipe;
            }
            if (detached || source.MasterRecipeID != null || scope.Kind != EditorResetKind.Tool) candidate.Values[(int)Parameter.Strength] = 1;
            if (scope.Kind != EditorResetKind.Tool) {
                candidate = candidate with { OpticalDiffusion = null, FilmEmulsion = null };
            }
            look = null;
        }
        else candidate = ResetGroup(scope.Group, candidate, defaults.Settings);
        if (!analog && !source.IsOverlayRecipeActive) candidate = candidate with { OpticalDiffusion = edit.Settings.OpticalDiffusion, FilmEmulsion = edit.Settings.FilmEmulsion };
        var result = new SavedEdit(edit.Identity, candidate, look);
        try { Validate(scope, result); }
        catch (Exception error) when (error is ArgumentException or System.IO.InvalidDataException) {
            return new(EditorResetStatus.Blocked, Reason: error.Message);
        }
        if (detached && !SameEffective(edit, result))
            return new(EditorResetStatus.Blocked, Reason: "Independent settings cannot preserve final core Float values.");
        var materialized = new List<string>();
        if (detached) {
            foreach (var parameter in Enum.GetValues<Parameter>())
                if (parameter != Parameter.Strength && source.Values[(int)parameter] != candidate.Values[(int)parameter])
                    materialized.Add(ParameterSpec.All[(int)parameter].Title);
            if (!(source.Hsl ?? new()).Equals(candidate.Hsl ?? new())) materialized.Add("HSL");
            if (source.CameraWhiteBalance != candidate.CameraWhiteBalance) materialized.Add("白平衡");
            var beforeTone = source.ToneControls ?? new(); var afterTone = candidate.ToneControls ?? new();
            if (beforeTone.BlackPoint != afterTone.BlackPoint) materialized.Add("黑场");
            if (beforeTone.WhitePoint != afterTone.WhitePoint) materialized.Add("白场");
            if (beforeTone.Vibrance != afterTone.Vibrance) materialized.Add("鲜艳度");
            var beforeAtmosphere = source.Atmosphere ?? new(); var afterAtmosphere = candidate.Atmosphere ?? new();
            if (beforeAtmosphere.Clarity != afterAtmosphere.Clarity) materialized.Add("清晰度");
            if (beforeAtmosphere.Dehaze != afterAtmosphere.Dehaze) materialized.Add("去朦胧");
            if (beforeAtmosphere.Texture != afterAtmosphere.Texture) materialized.Add("纹理");
            if (!(source.Curve ?? new()).Equals(candidate.Curve ?? new())) materialized.Add("曲线");
            if ((source.ColorGrading ?? new()) != (candidate.ColorGrading ?? new())) materialized.Add("颜色分级");
            if ((source.CameraCalibration ?? new()) != (candidate.CameraCalibration ?? new())) materialized.Add("相机校准");
            if ((source.SelectiveColor ?? new()) != (candidate.SelectiveColor ?? new())) materialized.Add("可选颜色");
            var beforeOptics = source.FilmOptics ?? new(); var afterOptics = candidate.FilmOptics ?? new();
            if (beforeOptics.HalationAmount != afterOptics.HalationAmount || beforeOptics.HalationThreshold != afterOptics.HalationThreshold ||
                beforeOptics.HalationRadius != afterOptics.HalationRadius || beforeOptics.HalationHue != afterOptics.HalationHue) materialized.Add("光晕");
            if (beforeOptics.BloomAmount != afterOptics.BloomAmount || beforeOptics.BloomThreshold != afterOptics.BloomThreshold ||
                beforeOptics.BloomRadius != afterOptics.BloomRadius) materialized.Add("柔光");
            if ((source.Effects ?? new()).GrainAmount != (candidate.Effects ?? new()).GrainAmount) materialized.Add("颗粒");
        }
        return new(EditorResetStatus.Ready, result,
            RequiresConfirmationFor(scope, materialized.Count),
            detached ? "Recipe values and white balance are materialized as independent adjustments." : null, materialized);
    }
    public static bool ShowsProcessingVersionPicker(bool isRawSource, bool isX3fSource, Adjustments settings, bool isCameraRawHDR = false) =>
        !isX3fSource && (!settings.IsHDREditing || (isRawSource && isCameraRawHDR));
    public static bool ShowsRawDetailToggle(bool isRawSource, bool isX3fSource, Adjustments settings, bool sourceSupportsRawDetail = true, bool isCameraRawHDR = false) =>
        isRawSource && !isX3fSource && sourceSupportsRawDetail && settings.Processing.SupportsRawFrontEndV4 && (!settings.IsHDREditing || isCameraRawHDR);
    public static bool CanToggleRawDetail(bool isRawSource, bool isX3fSource, Adjustments settings, bool locked, bool sourceSupportsRawDetail = true, bool isCameraRawHDR = false) =>
        ShowsRawDetailToggle(isRawSource, isX3fSource, settings, sourceSupportsRawDetail, isCameraRawHDR) && !settings.ActiveAIDenoise && !locked;
    public static bool ShowsCaptureSharpeningCard(bool isRawSource, bool isX3fSource, Adjustments settings, bool sourceSupportsRawDetail = true, bool isCameraRawHDR = false) =>
        isRawSource && !isX3fSource && sourceSupportsRawDetail && (!settings.IsHDREditing || isCameraRawHDR);
    public static bool ShowsCaptureSharpeningSwitchToV4(bool isRawSource, bool isX3fSource, Adjustments settings, bool sourceSupportsRawDetail = true, bool isCameraRawHDR = false) =>
        isRawSource && !isX3fSource && sourceSupportsRawDetail && settings.Processing.Version is >= 1 and <= 3 && (!settings.IsHDREditing || isCameraRawHDR);
    public static bool CanEditCaptureSharpening(bool isRawSource, bool isX3fSource, Adjustments settings, bool locked, bool sourceSupportsRawDetail = true, bool isCameraRawHDR = false) =>
        CanToggleRawDetail(isRawSource, isX3fSource, settings, locked, sourceSupportsRawDetail, isCameraRawHDR);
    public static bool IsCaptureSharpeningBaseline(CaptureSharpeningSettings settings, CaptureSharpeningSettings? baseline = null) =>
        baseline != null
            ? settings == baseline
            : settings.IsLegacyV4Default || settings.IsLegacyV4SimpleOff || settings.IsNewRawAutoDefault;
    private static CaptureSharpeningSettings ResolveDefaultCaptureSharpening(string path, ProcessingIdentity processing, CaptureSharpeningSettings effectiveCs, CaptureSharpeningSettings? baselineCaptureSharpening)
    {
        if (!processing.SupportsRawFrontEndV4 || PhotoInput.IsRaster(path) || PhotoInput.IsX3f(path))
            return CaptureSharpeningSettings.Default;
        if (baselineCaptureSharpening is { } baseline)
            return baseline;
        return IsCaptureSharpeningBaseline(effectiveCs) ? effectiveCs : CaptureSharpeningSettings.AutoDefault;
    }
    public static bool ShowsCameraInputProfileSection(bool isRawSource, bool isX3fSource, Adjustments settings) =>
        isRawSource && !isX3fSource && !settings.IsHDREditing && settings.Processing.SupportsRawFrontEndV4;
    public static bool CanEditCameraInputProfile(bool isRawSource, bool isX3fSource, Adjustments settings, bool locked) =>
        ShowsCameraInputProfileSection(isRawSource, isX3fSource, settings) && !locked;

    private static readonly Parameter[] LightParameters = [Parameter.Exposure, Parameter.Contrast, Parameter.Highlights, Parameter.Shadows, Parameter.ToneCurve];
    private static readonly Parameter[] ColorParameters = [Parameter.Temperature, Parameter.Tint, Parameter.Saturation];
    private static SavedEdit Defaults(SavedEdit edit, CaptureSharpeningSettings? baselineCaptureSharpening = null)
    {
        var defaultCs = ResolveDefaultCaptureSharpening(edit.Identity.Path, edit.Settings.Processing, edit.Settings.EffectiveCaptureSharpening, baselineCaptureSharpening);
        var defaultWavelet = DenoiseSettings.Baseline(edit.Settings.Processing.Version, edit.Identity.Path, edit.Settings.HDR is { Mode: HDRMode.Hdr });
        var state = new Adjustments {
            Processing = edit.Settings.Processing,
            CaptureSharpening = defaultCs,
            Denoise = defaultWavelet,
            InputProfile = edit.Settings.EffectiveInputProfile,
            X3fMode = edit.Settings.X3fMode,
            HDR = edit.Settings.HDR,
            HDRCameraAIEnabled = edit.Settings.HDRCameraAIEnabled,
            ProRAWDecodeVersion = edit.Settings.ProRAWDecodeVersion
        };
        if (PhotoInput.IsRaw(edit.Identity.Path)) state.ResolveWhiteBalance(edit.Settings.AsShotTemperature is {} t && edit.Settings.AsShotTint is {} tint ? (t, tint) : null);
        state = PhotoInput.PrepareInputSettings(edit.Identity.Path, state);
        return new(edit.Identity, state.Capture(), null);
    }
    private static AdjustmentSnapshot ResetGroup(EditorAdjustmentGroup group, AdjustmentSnapshot value, AdjustmentSnapshot defaults)
    {
        var parameters = group switch {
            EditorAdjustmentGroup.Light => LightParameters, EditorAdjustmentGroup.Color => ColorParameters,
            EditorAdjustmentGroup.Detail => [Parameter.Sharpening], _ => Array.Empty<Parameter>()
        };
        foreach (var parameter in parameters) value.Values[(int)parameter] =
            group == EditorAdjustmentGroup.Color && parameter == Parameter.Tint && value.IsLegacyMasterRecipeActive ? 0 : defaults.Values[(int)parameter];
        return group switch {
            EditorAdjustmentGroup.Light => value with { ExposureMode = defaults.ExposureMode, Curve = null,
                ToneControls = (value.ToneControls ?? new()) with { BlackPoint = 0, WhitePoint = 0 } },
            EditorAdjustmentGroup.Color => value with { CameraWhiteBalance = true, Hsl = new(), ColorGrading = null,
                ToneControls = (value.ToneControls ?? new()) with { Vibrance = 0 },
                CameraCalibration = null, PointColor = null, SelectiveColor = null, BwMixer = null,
                AsShotTemperature = defaults.AsShotTemperature, AsShotTint = defaults.AsShotTint },
            EditorAdjustmentGroup.Effects => value with { Effects = defaults.Effects, Atmosphere = null, FilmOptics = null },
            EditorAdjustmentGroup.Detail => value with { Denoise = defaults.Denoise, DisplayChromaDenoise = defaults.DisplayChromaDenoise, AIDenoiseEnabled = false, AIDenoiseBlend = null, AIDenoiseMode = null, SharpenV2 = null, RawDetail = defaults.RawDetail, CaptureSharpening = defaults.CaptureSharpening },
            EditorAdjustmentGroup.Geometry => value with { Geometry = defaults.Geometry, Lens = defaults.Lens },
            _ => value
        };
    }
    private static AdjustmentSnapshot ResetTool(EditorAdjustmentTool tool, AdjustmentSnapshot value, AdjustmentSnapshot defaults)
    {
        if (HdrRenditionParameterFor(tool) != null) return value;
        if (AtmosphereParameterFor(tool) is {} atmosphereParameter)
            return value with { Atmosphere = (value.Atmosphere ?? new()).With(atmosphereParameter, 0) };
        if (ToneParameterFor(tool) is {} toneParameter)
            return value with { ToneControls = (value.ToneControls ?? new()).With(toneParameter, 0) };
        switch (tool) {
            case EditorAdjustmentTool.ToneCurve:
                value.Values[(int)Parameter.ToneCurve] = defaults.Values[(int)Parameter.ToneCurve];
                return value with { Curve = null };
            case EditorAdjustmentTool.WhiteBalance:
                value.Values[(int)Parameter.Temperature] = defaults.Values[(int)Parameter.Temperature];
                value.Values[(int)Parameter.Tint] = value.IsLegacyMasterRecipeActive ? 0 : defaults.Values[(int)Parameter.Tint];
                return value with { CameraWhiteBalance = defaults.CameraWhiteBalance };
            case EditorAdjustmentTool.ColorGrading: return value with { ColorGrading = null };
            case EditorAdjustmentTool.Hsl: return value with { Hsl = new() };
            case EditorAdjustmentTool.PointColor: return value with { PointColor = null };
            case EditorAdjustmentTool.SelectiveColor: return value with { SelectiveColor = null };
            case EditorAdjustmentTool.BwMixer: return value with { BwMixer = null };
            case EditorAdjustmentTool.CameraCalibration: return value with { CameraCalibration = null };
            case EditorAdjustmentTool.Vignette:
            case EditorAdjustmentTool.Grain:
                var effects = value.Effects ?? new();
                foreach (var spec in PhotoEffectSpec.All.Where(spec => spec.IsVignette == (tool == EditorAdjustmentTool.Vignette)))
                    effects = SetEffectDefault(effects, spec.Id);
                if (tool == EditorAdjustmentTool.Grain)
                    effects = effects with { GrainToneCurve = GrainToneCurve.Legacy, GrainFormatPreset = GrainFormatPreset.Custom };
                return value with { Effects = effects };
            case EditorAdjustmentTool.Halation:
                var resetHalation = (value.FilmOptics ?? new()).ResetHalation();
                return value with { FilmOptics = resetHalation.IsDefault ? null : resetHalation };
            case EditorAdjustmentTool.Bloom:
                var resetBloom = (value.FilmOptics ?? new()).ResetBloom();
                return value with { FilmOptics = resetBloom.IsDefault ? null : resetBloom };
            case EditorAdjustmentTool.Denoise: return value with { Denoise = defaults.Denoise, DisplayChromaDenoise = defaults.DisplayChromaDenoise, AIDenoiseEnabled = false, AIDenoiseBlend = null, AIDenoiseMode = null };
            case EditorAdjustmentTool.Sharpening:
                value.Values[(int)Parameter.Sharpening] = defaults.Values[(int)Parameter.Sharpening];
                return value with { SharpenV2 = null };
            case EditorAdjustmentTool.Geometry: return value with { Geometry = defaults.Geometry };
            case EditorAdjustmentTool.Lens: return value with { Lens = defaults.Lens };
            default:
                var parameter = ParameterFor(tool); value.Values[(int)parameter] = defaults.Values[(int)parameter];
                return tool == EditorAdjustmentTool.Exposure ? value with { ExposureMode = defaults.ExposureMode } : value;
        }
    }
    private static PhotoEffectsSettings SetEffectDefault(PhotoEffectsSettings effects, PhotoEffectParameter parameter) => parameter switch {
        PhotoEffectParameter.VignetteAmount => effects with { VignetteAmount = 0 },
        PhotoEffectParameter.VignetteMidpoint => effects with { VignetteMidpoint = 50 },
        PhotoEffectParameter.VignetteRoundness => effects with { VignetteRoundness = 0 },
        PhotoEffectParameter.VignetteFeather => effects with { VignetteFeather = 50 },
        PhotoEffectParameter.VignetteHighlights => effects with { VignetteHighlights = 0 },
        PhotoEffectParameter.GrainAmount => effects with { GrainAmount = 0 },
        PhotoEffectParameter.GrainSize => effects with { GrainSize = 25 },
        PhotoEffectParameter.GrainRoughness => effects with { GrainRoughness = 50 },
        _ => throw new ArgumentOutOfRangeException(nameof(parameter))
    };
    private static bool SameScope(EditorResetScope scope, SavedEdit value, SavedEdit defaults, bool analogAvailable, CaptureSharpeningSettings? baselineCaptureSharpening = null)
    {
        if (!analogAvailable) value = value with { Settings = value.Settings with { OpticalDiffusion = null, FilmEmulsion = null } };
        value = value with { Settings = value.Settings.Normalized() };
        if (value.Settings.HDR is { Mode: HDRMode.Hdr }) return ResetHDR(scope, value.Identity.Path, value.Settings, baselineCaptureSharpening) == value.Settings;
        if (PhotoInput.IsRaster(value.Identity.Path)) {
            var hasDormantRawWb = !value.Settings.CameraWhiteBalance || value.Settings.AsShotTemperature != null;
            var comparable = value.Settings.Copy() with {
                ExposureMode = defaults.Settings.ExposureMode,
                CameraWhiteBalance = defaults.Settings.CameraWhiteBalance,
                AsShotTemperature = defaults.Settings.AsShotTemperature,
                AsShotTint = defaults.Settings.AsShotTint
            };
            if (hasDormantRawWb || comparable.IsLegacyMasterRecipeActive)
                comparable.Values[(int)Parameter.Temperature] = defaults.Settings.Values[(int)Parameter.Temperature];
            if (hasDormantRawWb && !comparable.IsLegacyMasterRecipeActive)
                comparable.Values[(int)Parameter.Tint] = defaults.Settings.Values[(int)Parameter.Tint];
            value = value with { Settings = comparable };
        }
        if (scope.Kind == EditorResetKind.All) return value.Look == null && value.Settings.SameAs(defaults.Settings);
        if (scope.Kind == EditorResetKind.LocalMasks) return value.Settings.LocalMasks?.NormalizedOrNull() == null;
        if (scope.Kind == EditorResetKind.SpotHeal) return value.Settings.SpotHeal?.NormalizedOrNull() == null;
        if (scope.Kind == EditorResetKind.AllGrading) return (value.Settings.ColorGrading ?? new()).IsDefault;
        if (scope.Kind == EditorResetKind.GradingGlobal) return (value.Settings.ColorGrading ?? new()).Global.IsDefault;
        if (scope.Kind == EditorResetKind.GradingZone) return (value.Settings.ColorGrading ?? new())[scope.Zone].IsDefault;
        if (scope.Kind == EditorResetKind.AllHsl) return (value.Settings.Hsl ?? new()).IsIdentity;
        if (scope.Kind == EditorResetKind.HslChannel) return Enumerable.Range(0, 3).All(axis => (value.Settings.Hsl ?? new()).Value(axis, scope.Channel) == 0);
        if (scope.Kind == EditorResetKind.Tool) {
            if (scope.Tool == EditorAdjustmentTool.Film) return value.Look == null && value.Settings.MasterRecipeID == null;
            if (scope.Tool == EditorAdjustmentTool.MasterRecipe) return value.Settings.MasterRecipeID == null;
            return value.Settings.SameAs(ResetTool(scope.Tool, value.Settings.Copy(), defaults.Settings));
        }
        if (scope.Group == EditorAdjustmentGroup.Looks) return value.Look == null && value.Settings.MasterRecipeID == null && value.Settings.Values[0] == 1 && value.Settings.OpticalDiffusion == null && value.Settings.FilmEmulsion == null;
        var groupDefaults = defaults.Settings.Copy();
        if (scope.Group == EditorAdjustmentGroup.Color && value.Settings.IsLegacyMasterRecipeActive) groupDefaults.Values[(int)Parameter.Tint] = 0;
        return value.Settings.SameAs(ResetGroup(scope.Group, value.Settings.Copy(), groupDefaults));
    }

    internal static bool ResetsAI(EditorResetScope scope) => scope.Kind == EditorResetKind.All ||
        scope.Kind == EditorResetKind.Group && scope.Group == EditorAdjustmentGroup.Detail ||
        scope.Kind == EditorResetKind.Tool && scope.Tool == EditorAdjustmentTool.Denoise;

    internal static bool ClearsMigrationReceipt(EditorResetScope scope) => scope.Kind == EditorResetKind.All;

    private static AdjustmentSnapshot ResetHDR(EditorResetScope scope, string path, AdjustmentSnapshot settings, CaptureSharpeningSettings? baselineCaptureSharpening = null)
    {
        var reset = settings with { HDR = ResetHDR(scope, settings.HDR!), HDRCameraAIEnabled = settings.HDRCameraAIEnabled && !ResetsAI(scope), AIDenoiseMode = ResetsAI(scope) ? null : settings.AIDenoiseMode };
        if ((scope.Kind == EditorResetKind.All || (scope.Kind == EditorResetKind.Group && scope.Group == EditorAdjustmentGroup.Detail)) &&
            settings.Processing.SupportsRawFrontEndV4 && !PhotoInput.IsRaster(path) && !PhotoInput.IsX3f(path))
        {
            var defaultCs = ResolveDefaultCaptureSharpening(path, settings.Processing, settings.EffectiveCaptureSharpening, baselineCaptureSharpening);
            if (settings.EffectiveCaptureSharpening != defaultCs)
                reset = reset with { RawDetail = defaultCs.Enabled ? null : false, CaptureSharpening = defaultCs.RequiresSchemaV27 ? defaultCs : null };
        }
        return reset;
    }

    private static HDRSettings ResetHDR(EditorResetScope scope, HDRSettings value)
    {
        if (scope.Kind == EditorResetKind.All) return value.Reset() with { Mode = value.Mode };
        if (scope.Kind == EditorResetKind.Group)
        {
            return scope.Group switch {
                EditorAdjustmentGroup.Looks => value.WithLook(new()),
                EditorAdjustmentGroup.Light => value.WithTone(new()) with { Exposure = 0, Contrast = 0, Highlights = 0, Shadows = 0 },
                EditorAdjustmentGroup.Color => value.WithColor(new()) with { Temperature = 6500, Tint = 0, Saturation = 0 },
                EditorAdjustmentGroup.Effects => value.WithEffects(new())
                    .WithDetail(value.DetailSettings with { Clarity = 0, Dehaze = 0 }),
                EditorAdjustmentGroup.Detail => value.WithDetail(value.DetailSettings with { Sharpening = 0, Denoise = 0 }),
                EditorAdjustmentGroup.Geometry => value with { Geometry = new() },
                EditorAdjustmentGroup.HdrRendition => value.WithRendition(new()),
                _ => value
            };
        }
        var color = value.ColorSettings;
        if (scope.Kind == EditorResetKind.AllGrading) return value.WithColor(color with { Grading = new() });
        if (scope.Kind == EditorResetKind.GradingGlobal)
            return value.WithColor(color with { Grading = color.Grading with { Global = new() } });
        if (scope.Kind == EditorResetKind.GradingZone)
            return value.WithColor(color with { Grading = color.Grading.With(scope.Zone, new()) });
        if (scope.Kind == EditorResetKind.AllHsl) return value.WithColor(color with { Hsl = new() });
        if (scope.Kind == EditorResetKind.HslChannel)
        {
            var hsl = color.Hsl;
            for (int axis = 0; axis < 3; ++axis) hsl = hsl.WithValue(axis, scope.Channel, 0);
            return value.WithColor(color with { Hsl = hsl });
        }
        if (scope.Kind != EditorResetKind.Tool) return value;
        var effects = value.EffectSettings;
        var defaults = PhotoEffectsSettings.Default;
        return scope.Tool switch {
            EditorAdjustmentTool.Film => value.WithLook(new()),
            EditorAdjustmentTool.Exposure => value with { Exposure = 0 },
            EditorAdjustmentTool.Highlights => value with { Highlights = 0 },
            EditorAdjustmentTool.Shadows => value with { Shadows = 0 },
            EditorAdjustmentTool.Contrast => value with { Contrast = 0 },
            EditorAdjustmentTool.BlackPoint => value.WithTone(value.ToneSettings with { BlackPoint = 0 }),
            EditorAdjustmentTool.WhitePoint => value.WithTone(value.ToneSettings with { WhitePoint = 0 }),
            EditorAdjustmentTool.ToneCurve => value.WithTone(value.ToneSettings with { CurveStrength = 0, Curve = new() }),
            EditorAdjustmentTool.Saturation => value with { Saturation = 0 },
            EditorAdjustmentTool.Vibrance => value.WithColor(color with { Vibrance = 0 }),
            EditorAdjustmentTool.Hsl => value.WithColor(color with { Hsl = new() }),
            EditorAdjustmentTool.ColorGrading => value.WithColor(color with { Grading = new() }),
            EditorAdjustmentTool.Vignette => value.WithEffects(defaults with {
                GrainAmount=effects.GrainAmount, GrainSize=effects.GrainSize, GrainRoughness=effects.GrainRoughness }),
            EditorAdjustmentTool.Grain => value.WithEffects(effects with {
                GrainAmount=defaults.GrainAmount, GrainSize=defaults.GrainSize, GrainRoughness=defaults.GrainRoughness }),
            EditorAdjustmentTool.Clarity => value.WithDetail(value.DetailSettings with { Clarity = 0 }),
            EditorAdjustmentTool.Dehaze => value.WithDetail(value.DetailSettings with { Dehaze = 0 }),
            EditorAdjustmentTool.Sharpening => value.WithDetail(value.DetailSettings with { Sharpening = 0 }),
            EditorAdjustmentTool.Denoise => value.WithDetail(value.DetailSettings with { Denoise = 0 }),
            EditorAdjustmentTool.WhiteBalance => value with { Temperature = 6500, Tint = 0 },
            EditorAdjustmentTool.Geometry => value with { Geometry = new() },
            _ when HdrRenditionParameterFor(scope.Tool) is { } rendition =>
                value.WithRendition(value.RenditionSettings.With(rendition, 0)),
            _ => value
        };
    }
    private static void Validate(EditorResetScope scope, SavedEdit edit)
    {
        if (!Enum.IsDefined(scope.Zone) || !Enum.IsDefined(scope.Kind) || !Enum.IsDefined(scope.Group) || !Enum.IsDefined(scope.Tool) || scope.Kind == EditorResetKind.HslChannel && scope.Channel is < 0 or > 7)
            throw new ArgumentOutOfRangeException(nameof(scope));
        if (string.IsNullOrWhiteSpace(edit.Identity.Path) || !PhotoInput.IsRaw(edit.Identity.Path) && !PhotoInput.IsRaster(edit.Identity.Path))
            throw new System.IO.InvalidDataException("Unsupported photo identity.");
        _ = edit.Settings.Restore();
        if (edit.Settings.AsShotTemperature.HasValue != edit.Settings.AsShotTint.HasValue ||
            edit.Settings.AsShotTemperature is {} t && (!double.IsFinite(t) || t is < 2000 or > 50000) ||
            edit.Settings.AsShotTint is {} tint && (!double.IsFinite(tint) || tint is < -150 or > 150))
            throw new System.IO.InvalidDataException("Invalid as-shot calibration.");
    }
    private static Native.Request EffectiveRequest(string path, Adjustments state)
    {
        var request = PhotoInput.PrepareInputSettings(path, state).Request(path, null, 64, null);
        if (PhotoInput.IsRaster(path) && state.IsLegacyMasterRecipeActive) { request.WbMode = 0; request.Temperature = 6500; request.Tint = 0; }
        return request;
    }
    private static bool SameEffective(SavedEdit before, SavedEdit after)
    {
        var a = before.Settings.Restore(); var b = after.Settings.Restore();
        var x = EffectiveRequest(before.Identity.Path, a); var y = EffectiveRequest(after.Identity.Path, b);
        return a.X3fMode == b.X3fMode && x.ExposureEv == y.ExposureEv && x.Contrast == y.Contrast && x.Highlights == y.Highlights &&
            x.Shadows == y.Shadows && x.Saturation == y.Saturation && x.ToneCurve == y.ToneCurve && x.Sharpening == y.Sharpening &&
            x.WbMode == y.WbMode && x.Temperature == y.Temperature && x.Tint == y.Tint && a.ExposureMode == b.ExposureMode &&
            a.RenderHsl.Values.Select(v => (float)v).SequenceEqual(b.RenderHsl.Values.Select(v => (float)v)) &&
            a.RenderToneControls == b.RenderToneControls && a.RenderAtmosphere == b.RenderAtmosphere && a.RenderGrading == b.RenderGrading && a.RenderCurve == b.RenderCurve && a.AIDenoiseEnabled == b.AIDenoiseEnabled && a.AIDenoiseStrength == b.AIDenoiseStrength && a.AIDenoiseMode == b.AIDenoiseMode && a.RenderEffects == b.RenderEffects && a.Denoise == b.Denoise && a.DisplayChromaDenoise == b.DisplayChromaDenoise && a.Geometry == b.Geometry && a.Lens == b.Lens &&
            a.RenderCalibration == b.RenderCalibration && a.PointColor == b.PointColor && a.RenderSelectiveColor == b.RenderSelectiveColor && a.BwMixer == b.BwMixer && a.SharpenV2 == b.SharpenV2 && a.RenderFilmOptics == b.RenderFilmOptics;
    }

    public static string? CollapsedSummary(EditorAdjustmentTool tool, Adjustments settings, bool isRaw, string? lookSummary = null)
    {
        var inv = CultureInfo.InvariantCulture;
        static string SignedInt(double v, string suffix = "")
        {
            var r = (int)Math.Round(v, MidpointRounding.AwayFromZero);
            return string.Create(CultureInfo.InvariantCulture, $"{(r >= 0 ? "+" : "")}{r}{suffix}");
        }

        switch (tool)
        {
            case EditorAdjustmentTool.Film:
                return string.IsNullOrWhiteSpace(lookSummary) ? null : lookSummary;
            case EditorAdjustmentTool.MasterRecipe:
                return settings.Recipe is { } recipe ? Loc.Text(recipe.Name) : null;
            case EditorAdjustmentTool.Strength:
                return string.Format(inv, "{0:0}%", ParameterSpec.All[(int)Parameter.Strength].ToDisplay(settings[Parameter.Strength]));
            case EditorAdjustmentTool.Exposure:
            {
                var ev = ParameterSpec.All[(int)Parameter.Exposure].ToDisplay(settings[Parameter.Exposure]);
                return string.Format(inv, "{0:+0.00;-0.00;+0.00} EV", ev);
            }
            case EditorAdjustmentTool.Highlights:
                return SignedInt(ParameterSpec.All[(int)Parameter.Highlights].ToDisplay(settings[Parameter.Highlights]), "%");
            case EditorAdjustmentTool.Shadows:
                return SignedInt(ParameterSpec.All[(int)Parameter.Shadows].ToDisplay(settings[Parameter.Shadows]), "%");
            case EditorAdjustmentTool.Contrast:
                return SignedInt(ParameterSpec.All[(int)Parameter.Contrast].ToDisplay(settings[Parameter.Contrast]), "%");
            case EditorAdjustmentTool.BlackPoint:
                return SignedInt(settings.EditingToneValue(ToneControlParameter.BlackPoint), "%");
            case EditorAdjustmentTool.WhitePoint:
                return SignedInt(settings.EditingToneValue(ToneControlParameter.WhitePoint), "%");
            case EditorAdjustmentTool.ToneCurve:
                return !settings.EditingCurve.IsDefault
                    ? Loc.Text("自定义")
                    : SignedInt(ParameterSpec.All[(int)Parameter.ToneCurve].ToDisplay(settings[Parameter.ToneCurve]), "%");
            case EditorAdjustmentTool.WhiteBalance:
            {
                if (DisplayV5RelativeWhiteBalance.UsesRelativeSlider(settings, isRaw))
                {
                    var tempText = DisplayV5RelativeWhiteBalance.FormattedSlider(DisplayV5RelativeWhiteBalance.SliderFromKelvin(settings[Parameter.Temperature]), inv);
                    var clampedTint = DisplayV5RelativeWhiteBalance.ClampedTint(settings[Parameter.Tint]);
                    return Math.Abs(clampedTint) >= 0.5
                        ? string.Format(inv, "{0} · {1}", tempText, SignedInt(clampedTint))
                        : tempText;
                }
                var temp = (int)Math.Round(settings[Parameter.Temperature], MidpointRounding.AwayFromZero);
                var tint = settings[Parameter.Tint];
                return Math.Abs(tint) >= 0.5
                    ? string.Format(inv, "{0} K · {1}", temp, SignedInt(tint))
                    : string.Format(inv, "{0} K", temp);
            }
            case EditorAdjustmentTool.Saturation:
                return SignedInt(ParameterSpec.All[(int)Parameter.Saturation].ToDisplay(settings[Parameter.Saturation]), "%");
            case EditorAdjustmentTool.Vibrance:
                return SignedInt(settings.EditingToneValue(ToneControlParameter.Vibrance), "%");
            case EditorAdjustmentTool.Hsl:
            {
                var hsl = settings.EditingHsl;
                var channels = 0;
                for (var ch = 0; ch < 8; ch++)
                {
                    if (hsl.Value(0, ch) != 0 || hsl.Value(1, ch) != 0 || hsl.Value(2, ch) != 0)
                        channels++;
                }
                return Loc.Format("{0} 通道", Math.Max(1, channels));
            }
            case EditorAdjustmentTool.PointColor:
                return settings.PointColor.Swatches.Count > 0
                    ? Loc.Format("{0} 色板", settings.PointColor.Swatches.Count)
                    : Loc.Text("自定义");
            case EditorAdjustmentTool.SelectiveColor:
            {
                var bands = settings.SelectiveColor.Bands;
                var count = new[]
                {
                    bands.Reds, bands.Yellows, bands.Greens, bands.Cyans, bands.Blues, bands.Magentas,
                    bands.Whites, bands.Neutrals, bands.Blacks
                }.Count(b => !b.IsDefault);
                return count > 0 ? Loc.Format("{0} 通道", count) : Loc.Text("自定义");
            }
            case EditorAdjustmentTool.BwMixer:
                return settings.BwMixer.Enabled ? Loc.Text("已开启") : Loc.Text("自定义");
            case EditorAdjustmentTool.ColorGrading:
            {
                var grading = settings.EditingGrading;
                var active = new[] { ColorGradingZone.Shadows, ColorGradingZone.Midtones, ColorGradingZone.Highlights }
                    .Count(z => !grading[z].IsDefault) + (grading.Global.IsDefault ? 0 : 1);
                return active > 0 ? Loc.Format("{0} 通道", active) : Loc.Text("自定义");
            }
            case EditorAdjustmentTool.CameraCalibration:
                return Loc.Text("自定义");
            case EditorAdjustmentTool.Clarity:
                return SignedInt(settings.EditingAtmosphereValue(AtmosphereParameter.Clarity), "%");
            case EditorAdjustmentTool.Dehaze:
                return SignedInt(settings.EditingAtmosphereValue(AtmosphereParameter.Dehaze), "%");
            case EditorAdjustmentTool.Texture:
                return SignedInt(settings.EditingAtmosphereValue(AtmosphereParameter.Texture), "%");
            case EditorAdjustmentTool.Vignette:
            {
                var amt = settings.EditingEffects.VignetteAmount;
                return amt != 0 ? SignedInt(amt) : Loc.Text("自定义");
            }
            case EditorAdjustmentTool.Grain:
            {
                var amt = settings.EditingEffects.GrainAmount;
                return amt > 0 ? SignedInt(amt) : Loc.Text("自定义");
            }
            case EditorAdjustmentTool.Halation:
            {
                var amt = settings.FilmOptics.HalationAmount;
                return amt > 0 ? SignedInt(amt) : Loc.Text("自定义");
            }
            case EditorAdjustmentTool.Bloom:
            {
                var amt = settings.FilmOptics.BloomAmount;
                return amt > 0 ? SignedInt(amt) : Loc.Text("自定义");
            }
            case EditorAdjustmentTool.Denoise:
                if (!settings.IsHDREditing && settings.AIDenoiseEnabled)
                    return string.Format(inv, "AI {0:0}%", Math.Round(settings.AIDenoiseStrength, MidpointRounding.AwayFromZero));
                if (settings.IsHDREditing && settings.HDR is { } hdr)
                    return string.Format(inv, "{0:0}%", Math.Round(hdr.DetailSettings.Denoise * 100, MidpointRounding.AwayFromZero));
                return settings.Denoise.Enabled ? Loc.Text("已开启") : Loc.Text("自定义");
            case EditorAdjustmentTool.Sharpening:
            {
                var amount = (int)Math.Round(ParameterSpec.All[(int)Parameter.Sharpening].ToDisplay(settings[Parameter.Sharpening]), MidpointRounding.AwayFromZero);
                return amount != 0 ? string.Format(inv, "{0}%", amount) : Loc.Text("自定义");
            }
            case EditorAdjustmentTool.Geometry:
            {
                var deg = settings.Geometry.StraightenDegrees;
                return Math.Abs(deg) >= 0.05
                    ? string.Format(inv, "{0:+0.0;-0.0;+0.0}°", deg)
                    : Loc.Text("已开启");
            }
            case EditorAdjustmentTool.Lens:
                return settings.Lens.Enabled ? Loc.Text("已开启") : Loc.Text("自定义");
            case EditorAdjustmentTool.HdrPeakLimit:
                return string.Format(inv, "{0:0.0} EV", settings.EditingHDRRenditionValue(HDRRenditionParameter.PeakLimitEV));
            case EditorAdjustmentTool.HdrSdrExposure:
                return string.Format(inv, "{0:+0.0;-0.0;+0.0} EV", settings.EditingHDRRenditionValue(HDRRenditionParameter.SdrExposureEV));
            case EditorAdjustmentTool.HdrSdrContrast:
                return SignedInt(settings.EditingHDRRenditionValue(HDRRenditionParameter.SdrContrast), "%");
            case EditorAdjustmentTool.HdrSdrSaturation:
                return SignedInt(settings.EditingHDRRenditionValue(HDRRenditionParameter.SdrSaturation), "%");
            default:
                return null;
        }
    }
}
