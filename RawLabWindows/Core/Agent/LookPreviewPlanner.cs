namespace RawLab.Windows;

/// <summary>实时小图所属面板类型：大师配方与胶片外观共用同一套排队、取消与缓存上限。</summary>
public enum LookPreviewDomain
{
    MasterRecipe,
    Film
}

/// <summary>统一标识大师配方或胶片外观的单个小图条目。</summary>
public readonly struct LookPreviewItemId : IEquatable<LookPreviewItemId>
{
    public LookPreviewDomain Domain { get; }
    public string ItemId { get; }

    public LookPreviewItemId(LookPreviewDomain domain, string itemId)
    {
        Domain = domain;
        ItemId = itemId ?? throw new ArgumentNullException(nameof(itemId));
    }

    private StringComparer Comparer => Domain == LookPreviewDomain.Film
        ? StringComparer.OrdinalIgnoreCase
        : StringComparer.Ordinal;

    public bool Equals(LookPreviewItemId other) =>
        Domain == other.Domain && Comparer.Equals(ItemId, other.ItemId);

    public override bool Equals(object? obj) =>
        obj is LookPreviewItemId other && Equals(other);

    public override int GetHashCode() =>
        HashCode.Combine((int)Domain, Comparer.GetHashCode(ItemId));

    public static bool operator ==(LookPreviewItemId left, LookPreviewItemId right) => left.Equals(right);
    public static bool operator !=(LookPreviewItemId left, LookPreviewItemId right) => !left.Equals(right);

    public override string ToString() => $"{Domain}:{ItemId}";
}

/// <summary>决定大师配方实时小图像素的基线键（与当前配方及配方自有参数无关，切换配方可复用缓存）。</summary>
public sealed record MasterRecipePreviewKey(
    string SourceId,
    double? CustomTemperature,
    int ExposureMode,
    ProcessingIdentity Processing,
    X3fMode X3fMode,
    double RawNoiseReduction,
    GeometrySettings Geometry,
    LensSettings Lens,
    bool RawDetail = true,
    CameraInputProfileSettings? InputProfile = null,
    CaptureSharpeningSettings? CaptureSharpening = null,
    double BaseExposure = 0.0,
    double BaseHighlights = 0.0,
    double BaseShadows = 0.0,
    double? CustomTint = null);

/// <summary>决定胶片外观实时小图像素的完整基线键：包含当前照片身份与全部已做调整，唯独排除当前选中的胶片项本身。</summary>
public sealed class FilmLookPreviewKey : IEquatable<FilmLookPreviewKey>
{
    public string SourceId { get; }
    public bool IsRaw { get; }
    public bool AnalogAvailable { get; }
    public AdjustmentSnapshot NormalizedSettings { get; }

    public FilmLookPreviewKey(
        string sourceId,
        bool isRaw,
        bool analogAvailable,
        AdjustmentSnapshot normalizedSettings)
    {
        SourceId = sourceId ?? throw new ArgumentNullException(nameof(sourceId));
        IsRaw = isRaw;
        AnalogAvailable = analogAvailable;
        NormalizedSettings = normalizedSettings ?? throw new ArgumentNullException(nameof(normalizedSettings));
    }

    public bool Equals(FilmLookPreviewKey? other)
    {
        if (ReferenceEquals(this, other)) return true;
        if (other is null) return false;
        return string.Equals(SourceId, other.SourceId, StringComparison.Ordinal)
            && IsRaw == other.IsRaw
            && AnalogAvailable == other.AnalogAvailable
            && NormalizedSettings.SameAs(other.NormalizedSettings);
    }

    public override bool Equals(object? obj) => obj is FilmLookPreviewKey other && Equals(other);

    public override int GetHashCode()
    {
        var hash = new HashCode();
        hash.Add(SourceId, StringComparer.Ordinal);
        hash.Add(IsRaw);
        hash.Add(AnalogAvailable);
        hash.Add(NormalizedSettings.SettingsVersion);
        hash.Add(NormalizedSettings.Processing);
        hash.Add(NormalizedSettings.ExposureMode);
        hash.Add(NormalizedSettings.CameraWhiteBalance);
        hash.Add(NormalizedSettings.X3fMode);
        hash.Add(NormalizedSettings.Geometry);
        hash.Add(NormalizedSettings.Lens);
        foreach (var value in NormalizedSettings.Values)
            hash.Add(value == 0.0 ? 0.0 : value);
        hash.Add(NormalizedSettings.LocalMasks?.Layers.Count ?? 0);
        hash.Add(NormalizedSettings.SpotHeal?.Items.Count ?? 0);
        return hash.ToHashCode();
    }

    public static bool operator ==(FilmLookPreviewKey? left, FilmLookPreviewKey? right) => Equals(left, right);
    public static bool operator !=(FilmLookPreviewKey? left, FilmLookPreviewKey? right) => !Equals(left, right);
}

/// <summary>基线键同步结果：区分参数变化（保留旧图）与换照片/清空（立即重置界面）。</summary>
public readonly record struct LookPreviewKeySyncResult(bool Changed, bool ClearedUi);

/// <summary>大师配方与胶片外观实时小图的共用策略：尺寸、防抖、可视窗口排序与缓存上限。</summary>
public static class LookPreviewPlanner
{
    public const int ThumbnailLongEdge = 192;
    public const int RefreshDebounceMs = 200;
    public const string NeutralFilmItemId = "";
    public const int DefaultFilmNeighborPadding = 6;
    public const int DefaultMaxCachedEntries = 48;

    private static double NormZero(double v) => v == 0.0 ? 0.0 : v;

    public static MasterRecipePreviewKey? MakeMasterRecipeKey(string? sourceId, AdjustmentSnapshot settings, bool isRaw)
    {
        ArgumentNullException.ThrowIfNull(settings);
        if (string.IsNullOrEmpty(sourceId) || settings.HDR is { Mode: HDRMode.Hdr })
            return null;

        var legacy = settings.IsLegacyMasterRecipeActive;
        var exposure = !legacy && settings.Values.Length > (int)Parameter.Exposure
            ? NormZero(settings.Values[(int)Parameter.Exposure]) : 0.0;
        var highlights = !legacy && settings.Values.Length > (int)Parameter.Highlights
            ? NormZero(settings.Values[(int)Parameter.Highlights]) : 0.0;
        var shadows = !legacy && settings.Values.Length > (int)Parameter.Shadows
            ? NormZero(settings.Values[(int)Parameter.Shadows]) : 0.0;
        var temperature = settings.Values.Length > (int)Parameter.Temperature
            ? settings.Values[(int)Parameter.Temperature]
            : 6500.0;
        var tint = settings.Values.Length > (int)Parameter.Tint
            ? settings.Values[(int)Parameter.Tint]
            : 0.0;
        var customTemperature = isRaw
            ? (settings.CameraWhiteBalance ? (double?)null : temperature)
            : (!legacy && temperature != 6500.0 ? temperature : (double?)null);
        var customTint = legacy
            ? (double?)null
            : isRaw
                ? (settings.CameraWhiteBalance ? (double?)null : NormZero(tint))
                : (tint != 0.0 ? NormZero(tint) : (double?)null);

        var processing = ProcessingIdentity.Require(settings.Processing);
        return new MasterRecipePreviewKey(
            SourceId: sourceId,
            CustomTemperature: customTemperature,
            ExposureMode: isRaw ? settings.ExposureMode : 2,
            Processing: processing,
            X3fMode: isRaw ? settings.X3fMode : X3fMode.Legacy,
            RawNoiseReduction: 0.0,
            Geometry: settings.Geometry ?? new GeometrySettings(),
            Lens: isRaw ? (settings.Lens ?? new LensSettings()) : new LensSettings(),
            RawDetail: isRaw && processing.SupportsRawFrontEndV4 ? settings.EffectiveRawDetail : true,
            InputProfile: isRaw && processing.SupportsRawFrontEndV4 ? settings.EffectiveInputProfile : null,
            CaptureSharpening: isRaw && processing.SupportsRawFrontEndV4 ? settings.EffectiveCaptureSharpening : CaptureSharpeningSettings.Default,
            BaseExposure: exposure,
            BaseHighlights: highlights,
            BaseShadows: shadows,
            CustomTint: customTint);
    }

    public static MasterRecipePreviewKey? MakeMasterRecipeKey(string? sourceId, Adjustments settings, bool isRaw)
    {
        ArgumentNullException.ThrowIfNull(settings);
        if (string.IsNullOrEmpty(sourceId) || settings.IsHDREditing)
            return null;

        var legacy = settings.IsLegacyMasterRecipeActive;
        var exposure = legacy ? 0.0 : NormZero(settings[Parameter.Exposure]);
        var highlights = legacy ? 0.0 : NormZero(settings[Parameter.Highlights]);
        var shadows = legacy ? 0.0 : NormZero(settings[Parameter.Shadows]);
        var temperature = settings[Parameter.Temperature];
        var tint = settings[Parameter.Tint];
        var customTemperature = isRaw
            ? (settings.CameraWhiteBalance ? (double?)null : temperature)
            : (!legacy && temperature != 6500.0 ? temperature : (double?)null);
        var customTint = legacy
            ? (double?)null
            : isRaw
                ? (settings.CameraWhiteBalance ? (double?)null : NormZero(tint))
                : (tint != 0.0 ? NormZero(tint) : (double?)null);

        var processing = ProcessingIdentity.Require(settings.Processing);
        return new MasterRecipePreviewKey(
            SourceId: sourceId,
            CustomTemperature: customTemperature,
            ExposureMode: isRaw ? settings.ExposureMode : 2,
            Processing: processing,
            X3fMode: isRaw ? settings.X3fMode : X3fMode.Legacy,
            RawNoiseReduction: 0.0,
            Geometry: settings.Geometry,
            Lens: isRaw ? settings.Lens : new LensSettings(),
            RawDetail: isRaw && processing.SupportsRawFrontEndV4 ? settings.RawDetail : true,
            InputProfile: isRaw && processing.SupportsRawFrontEndV4 ? settings.InputProfile : null,
            CaptureSharpening: isRaw && processing.SupportsRawFrontEndV4 ? settings.CaptureSharpening : CaptureSharpeningSettings.Default,
            BaseExposure: exposure,
            BaseHighlights: highlights,
            BaseShadows: shadows,
            CustomTint: customTint);
    }

    /// <summary>构建单个大师配方的小图渲染参数：保留配方无关的 RAW/几何/白平衡基线，清除无关重度后期后再套用配方。</summary>
    public static Adjustments BuildMasterRecipePreviewSettings(Adjustments baseSettings, MasterRecipe recipe, bool isRaw = true)
    {
        ArgumentNullException.ThrowIfNull(baseSettings);
        ArgumentNullException.ThrowIfNull(recipe);

        var result = baseSettings.Clone();
        result.HDR = null;
        result.HDRCameraAIEnabled = false;
        result.ProRAWDecodeVersion = null;
        result.AIDenoiseEnabled = false;
        result.Denoise = new DenoiseSettings();
        result.DisplayChromaDenoise = 0;
        result.Set(Parameter.Sharpening, 0);
        result.Set(Parameter.ToneCurve, 0);
        result.SharpenV2 = new SharpenV2Settings();
        result.LocalMasks = new LocalMaskStackSettings();
        result.SpotHeal = new SpotHealSettings();
        result.PointColor = new PointColorSettings();
        result.SelectiveColor = new SelectiveColorSettings();
        result.Calibration = new CameraCalibrationSettings();
        result.BwMixer = new BwMixerSettings();
        result.FilmOptics = new FilmOpticsSettings();
        result.OpticalDiffusionJson = null;
        result.FilmEmulsionJson = null;
        result.Effects = new PhotoEffectsSettings();
        result.ToneControls = new ToneControlsSettings();
        result.Atmosphere = new AtmosphereSettings();
        result.ColorGrading = new ColorGradingSettings();
        result.Curve = new ToneCurveSettings();
        result.ApplyMasterRecipe(recipe, isRaw);
        return result;
    }

    /// <summary>按“点选某胶片后”的规则归一化参数：保留裁切、方向、白平衡、曝光、曲线、色彩、局部蒙版、污点修复与外观强度，仅移除旧大师配方与 HDR 状态。</summary>
    public static Adjustments BuildFilmPreviewSettings(Adjustments baseSettings, bool isRaw = true, bool analogAvailable = true)
    {
        ArgumentNullException.ThrowIfNull(baseSettings);

        var result = baseSettings.Clone();
        if (result.MasterRecipeID != null)
        {
            try
            {
                result.ClearMasterRecipe(isRaw);
            }
            catch
            {
                result.ClearMasterRecipeReferenceOnly();
            }
        }
        result.HDR = null;
        result.HDRCameraAIEnabled = false;
        result.ProRAWDecodeVersion = null;
        if (!analogAvailable)
        {
            result.OpticalDiffusionJson = null;
            result.FilmEmulsionJson = null;
        }
        return result;
    }

    public static FilmLookPreviewKey? MakeFilmKey(
        string? sourceId,
        Adjustments settings,
        bool isRaw,
        bool analogAvailable = true)
    {
        ArgumentNullException.ThrowIfNull(settings);
        if (string.IsNullOrEmpty(sourceId) || settings.IsHDREditing)
            return null;

        var normalized = BuildFilmPreviewSettings(settings, isRaw, analogAvailable);
        return new FilmLookPreviewKey(sourceId, isRaw, analogAvailable, normalized.Capture());
    }

    /// <summary>按可视项优先、其次紧邻可视区前后若干项排序；窗口之外的项不进入队列。</summary>
    public static (IReadOnlyList<string> Visible, IReadOnlyList<string> Nearby) PrioritizedFilmWindow(
        IReadOnlyList<string> ordered,
        IReadOnlySet<string> visible,
        int neighborPadding = DefaultFilmNeighborPadding)
    {
        ArgumentNullException.ThrowIfNull(ordered);
        ArgumentNullException.ThrowIfNull(visible);
        if (ordered.Count == 0 || visible.Count == 0)
            return (Array.Empty<string>(), Array.Empty<string>());

        var visibleLookup = visible as HashSet<string>;
        if (visibleLookup == null || !ReferenceEquals(visibleLookup.Comparer, StringComparer.OrdinalIgnoreCase))
            visibleLookup = new HashSet<string>(visible, StringComparer.OrdinalIgnoreCase);

        var visibleIndices = new List<int>();
        var visibleIds = new List<string>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        for (var i = 0; i < ordered.Count; i++)
        {
            var id = ordered[i];
            if (visibleLookup.Contains(id) && seen.Add(id))
            {
                visibleIndices.Add(i);
                visibleIds.Add(id);
            }
        }
        if (visibleIndices.Count == 0)
            return (Array.Empty<string>(), Array.Empty<string>());

        var pad = Math.Max(0, neighborPadding);
        var lower = Math.Max(0, visibleIndices[0] - pad);
        var upper = Math.Min(ordered.Count - 1, visibleIndices[^1] + pad);
        var candidates = new List<(int Distance, bool AfterVisible, int Index, string Id)>();
        for (var index = lower; index <= upper; index++)
        {
            var id = ordered[index];
            if (!seen.Add(id)) continue;
            var minDistance = int.MaxValue;
            var isAfterNearest = true;
            for (var j = 0; j < visibleIndices.Count; j++)
            {
                var vIdx = visibleIndices[j];
                var d = Math.Abs(index - vIdx);
                if (d < minDistance)
                {
                    minDistance = d;
                    isAfterNearest = index > vIdx;
                }
            }
            candidates.Add((minDistance, isAfterNearest, index, id));
        }

        // 距离可视区越近越先算；同距离优先算下方即将滚入的项。
        candidates.Sort(static (lhs, rhs) =>
        {
            var byDistance = lhs.Distance.CompareTo(rhs.Distance);
            if (byDistance != 0) return byDistance;
            if (lhs.AfterVisible != rhs.AfterVisible) return lhs.AfterVisible ? -1 : 1;
            return lhs.Index.CompareTo(rhs.Index);
        });

        var nearby = new List<string>(candidates.Count);
        for (var i = 0; i < candidates.Count; i++)
            nearby.Add(candidates[i].Id);
        return (visibleIds, nearby);
    }

    /// <summary>按当前可见项优先排列大师配方；若尚未传入可见集合，则按默认顺序返回其余项。</summary>
    public static (IReadOnlyList<MasterRecipe> Visible, IReadOnlyList<MasterRecipe> Remaining) PrioritizedMasterRecipes(
        IReadOnlyList<MasterRecipe>? recipes = null,
        IReadOnlySet<string>? visible = null)
    {
        recipes ??= MasterRecipe.All;
        if (visible == null || visible.Count == 0)
            return (Array.Empty<MasterRecipe>(), recipes);

        var vis = new List<MasterRecipe>();
        var rem = new List<MasterRecipe>();
        for (var i = 0; i < recipes.Count; i++)
        {
            var recipe = recipes[i];
            if (visible.Contains(recipe.Id))
                vis.Add(recipe);
            else
                rem.Add(recipe);
        }
        return (vis, rem);
    }
}

