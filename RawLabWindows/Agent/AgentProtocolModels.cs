using System.Runtime.InteropServices;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows.Agent;

public enum AgentIpcErrorCode
{
    InvalidRequest = -32600,
    MethodNotFound = -32601,
    InvalidParams = -32602,
    InternalError = -32603,
    WindowNotFound = -32004,
    PhotoNotOpen = -32004,
    UserRevoked = -32010,
    PermissionDenied = -32011,
    Unsupported = -32012,
    JumpConfirmationRequired = -32013,
    UserDeclinedJump = -32014,
    Busy = -32015
}

public static class AgentIpcErrorCodeExtensions
{
    public static string ToReason(this AgentIpcErrorCode code) => code switch
    {
        AgentIpcErrorCode.InvalidRequest => "invalid_request",
        AgentIpcErrorCode.MethodNotFound => "method_not_found",
        AgentIpcErrorCode.InvalidParams => "invalid_params",
        AgentIpcErrorCode.InternalError => "internal_error",
        AgentIpcErrorCode.WindowNotFound => "window_not_found",
        AgentIpcErrorCode.UserRevoked => "user_revoked",
        AgentIpcErrorCode.PermissionDenied => "permission_denied",
        AgentIpcErrorCode.Unsupported => "unsupported",
        AgentIpcErrorCode.JumpConfirmationRequired => "jump_confirmation_required",
        AgentIpcErrorCode.UserDeclinedJump => "user_declined_jump",
        AgentIpcErrorCode.Busy => "busy",
        _ => "internal_error"
    };
}

public sealed class AgentRpcException : Exception
{
    public AgentIpcErrorCode Code { get; }
    public IReadOnlyDictionary<string, object?>? ErrorData { get; }

    public AgentRpcException(
        AgentIpcErrorCode code,
        string message,
        IReadOnlyDictionary<string, object?>? data = null,
        Exception? inner = null)
        : base(message, inner)
    {
        Code = code;
        ErrorData = data;
    }

    public int RpcCode => (int)Code;
}

public enum AgentSessionSourceKind
{
    Mcp,
    Cli,
    Assistant
}

public static class AgentSessionSourceKindExtensions
{
    public static string ToWireString(this AgentSessionSourceKind kind) => kind switch
    {
        AgentSessionSourceKind.Mcp => "agent_mcp",
        AgentSessionSourceKind.Cli => "agent_cli",
        AgentSessionSourceKind.Assistant => "agent_assistant",
        _ => "agent_mcp"
    };

    public static EditSourceKind ToEditSourceKind(this AgentSessionSourceKind kind) => kind switch
    {
        AgentSessionSourceKind.Mcp => EditSourceKind.AgentMcp,
        AgentSessionSourceKind.Cli => EditSourceKind.AgentCli,
        AgentSessionSourceKind.Assistant => EditSourceKind.AgentAssistant,
        _ => EditSourceKind.AgentMcp
    };

    public static AgentSessionSourceKind ParseOrDefault(string? value) => value switch
    {
        "agent_mcp" => AgentSessionSourceKind.Mcp,
        "agent_cli" => AgentSessionSourceKind.Cli,
        "agent_assistant" => AgentSessionSourceKind.Assistant,
        _ => AgentSessionSourceKind.Mcp
    };
}

public sealed record AgentDiscoveryRecord
{
    [JsonPropertyName("version")]
    public int Version { get; init; } = 1;

    [JsonPropertyName("pid")]
    public int Pid { get; init; }

    [JsonPropertyName("endpoint")]
    public string Endpoint { get; init; } = "";

    [JsonPropertyName("token")]
    public string Token { get; init; } = "";

    [JsonPropertyName("window_id")]
    public string WindowId { get; init; } = "";

    [JsonPropertyName("active_photo_path")]
    public string? ActivePhotoPath { get; init; }

    [JsonPropertyName("started_at_ms")]
    public long StartedAtMs { get; init; }

    [JsonPropertyName("process_start_ms")]
    public long ProcessStartMs { get; init; }

    [JsonPropertyName("transport")]
    public string Transport { get; init; } = "named_pipe";

    [JsonPropertyName("capabilities")]
    public IReadOnlyList<string> Capabilities { get; init; } =
    [
        "capabilities",
        "get_state",
        "apply_edits",
        "render_preview",
        "get_scopes",
        "snapshot",
        "undo",
        "release",
        "end_session",
        "stop"
    ];
}

public sealed record AgentStepRecord(
    string Id,
    string SessionId,
    DateTimeOffset Timestamp,
    string Summary,
    string Method,
    IReadOnlyList<string> ChangedFields);

public sealed record AgentJumpCheckResult(
    bool RequiresConfirmation,
    IReadOnlyList<string> Reasons,
    double ExposureDeltaEv,
    double ShadowsDeltaUi);

public sealed record AgentSkinTargetWindow(
    double SatMin = 18.0,
    double SatMax = 48.0,
    double LightMin = 42.0,
    double LightMax = 78.0)
{
    public static readonly AgentSkinTargetWindow Default = new();

    public bool Contains(double satPct, double lightPct) =>
        satPct >= SatMin && satPct <= SatMax &&
        lightPct >= LightMin && lightPct <= LightMax;
}

public sealed record AgentSkinAnchorMetrics(
    bool Detected,
    double SaturationPct,
    double LightnessPct,
    bool InTargetWindow,
    string Label = "skin",
    double? HueDeg = null,
    double Luma = 0)
{
    public Dictionary<string, object?> ToDictionary() => new()
    {
        ["detected"] = Detected,
        ["luma"] = Math.Round(Luma, 3),
        ["hue_deg"] = Detected && HueDeg is { } h ? Math.Round(h, 1) : null,
        ["saturation_pct"] = Detected ? Math.Round(SaturationPct, 2) : null,
        ["lightness_pct"] = Detected ? Math.Round(LightnessPct, 2) : null,
        ["in_target_window"] = InTargetWindow,
        ["label"] = Label
    };
}

public sealed record AgentAnchorSampleMetrics(
    string Id,
    double NormX,
    double NormY,
    double Luma,
    double HueDeg,
    double SaturationPct,
    double LightnessPct,
    IReadOnlyList<int> Rgb8Bit,
    string NearestHslChannel)
{
    public Dictionary<string, object?> ToDictionary() => new()
    {
        ["id"] = Id,
        ["norm_x"] = Math.Round(NormX, 4),
        ["norm_y"] = Math.Round(NormY, 4),
        ["luma"] = Math.Round(Luma, 4),
        ["hue_deg"] = Math.Round(HueDeg, 2),
        ["saturation_pct"] = Math.Round(SaturationPct, 2),
        ["lightness_pct"] = Math.Round(LightnessPct, 2),
        ["rgb_8bit"] = Rgb8Bit,
        ["nearest_hsl_channel"] = NearestHslChannel
    };
}

public sealed record AgentScopesMetrics(
    int Width,
    int Height,
    double MeanLuma01,
    double LumaP05,
    double LumaP50,
    double LumaP95,
    double DynamicSpread,
    double ShadowCrushPct,
    double HighlightClipPct,
    double ChannelClipHighAnyPct,
    double OversatPct,
    double MeanSatPct,
    double P95SatPct,
    double ROverG,
    double BOverG,
    string CastHint,
    IReadOnlyList<int> Histogram,
    AgentSkinAnchorMetrics SkinAnchor,
    IReadOnlyList<AgentAnchorSampleMetrics> Anchors,
    double BlacksPct,
    double ShadowsPct,
    double MidtonesPct,
    double LightsPct,
    double HighlightsPct)
{
    public Dictionary<string, object?> ToDictionary() => new()
    {
        ["width"] = Width,
        ["height"] = Height,
        ["luma_mean"] = Math.Round(MeanLuma01, 4),
        ["luma_p05"] = Math.Round(LumaP05, 4),
        ["luma_p50"] = Math.Round(LumaP50, 4),
        ["luma_p95"] = Math.Round(LumaP95, 4),
        ["dynamic_spread"] = Math.Round(DynamicSpread, 4),
        ["shadow_clip_pct"] = Math.Round(ShadowCrushPct, 3),
        ["highlight_clip_pct"] = Math.Round(HighlightClipPct, 3),
        ["channel_clip_high_any_pct"] = Math.Round(ChannelClipHighAnyPct, 3),
        ["oversat_pct"] = Math.Round(OversatPct, 3),
        ["mean_sat_pct"] = Math.Round(MeanSatPct, 2),
        ["p95_sat_pct"] = Math.Round(P95SatPct, 2),
        ["r_over_g"] = Math.Round(ROverG, 4),
        ["b_over_g"] = Math.Round(BOverG, 4),
        ["cast_hint"] = CastHint,
        ["histogram"] = Histogram,
        ["tonal_zones_pct"] = new Dictionary<string, object?>
        {
            ["blacks_0_10"] = Math.Round(BlacksPct, 2),
            ["shadows_10_35"] = Math.Round(ShadowsPct, 2),
            ["midtones_35_65"] = Math.Round(MidtonesPct, 2),
            ["lights_65_90"] = Math.Round(LightsPct, 2),
            ["highlights_90_100"] = Math.Round(HighlightsPct, 2)
        },
        ["skin_anchor"] = SkinAnchor.ToDictionary(),
        ["anchors"] = Anchors.Select(a => a.ToDictionary()).ToList()
    };

    public bool HasRemainingAnomaly =>
        HighlightClipPct > 1.5 ||
        OversatPct > 2.0 ||
        (SkinAnchor.Detected && !SkinAnchor.InTargetWindow);
}

public sealed record AgentRegionAnchor(
    string Id,
    double NormX,
    double NormY,
    string Kind = "sample")
{
    public double RadiusNorm { get; init; } = 0.015;
}

public static class AgentBshAnalyzer
{
    public static byte[] Bgra8ToRgba8(byte[] bgra8, int width, int height, int strideBytes)
    {
        var outStride = checked(width * 4);
        var rgba = new byte[checked(outStride * height)];
        for (var y = 0; y < height; y++)
        {
            var srcRow = y * strideBytes;
            var dstRow = y * outStride;
            for (var x = 0; x < width; x++)
            {
                var si = srcRow + x * 4;
                var di = dstRow + x * 4;
                rgba[di + 0] = bgra8[si + 2];
                rgba[di + 1] = bgra8[si + 1];
                rgba[di + 2] = bgra8[si + 0];
                rgba[di + 3] = bgra8[si + 3];
            }
        }
        return rgba;
    }

    public static AgentScopesMetrics DiagnoseBgra8(
        byte[] bgra8,
        int width,
        int height,
        int strideBytes,
        uint[]? histogram = null,
        IReadOnlyList<AgentRegionAnchor>? anchors = null,
        AgentSkinTargetWindow? skinWindow = null)
    {
        var rgba8 = Bgra8ToRgba8(bgra8, width, height, strideBytes);
        return DiagnoseRgba8(rgba8, width, height, width * 4, histogram, anchors, skinWindow);
    }

    public static AgentScopesMetrics DiagnoseRgba8(
        byte[] rgba8,
        int width,
        int height,
        int strideBytes,
        uint[]? histogram = null,
        IReadOnlyList<AgentRegionAnchor>? anchors = null,
        AgentSkinTargetWindow? skinWindow = null)
    {
        ArgumentNullException.ThrowIfNull(rgba8);
        if (width <= 0 || height <= 0 || strideBytes < width * 4)
            throw new ArgumentException("Invalid image buffer dimensions for diagnosis.");

        var handle = GCHandle.Alloc(rgba8, GCHandleType.Pinned);
        try
        {
            var buf = new Native.Buffer
            {
                Data = handle.AddrOfPinnedObject(),
                Size = (nuint)rgba8.LongLength,
                Width = (uint)width,
                Height = (uint)height,
                Stride = (uint)strideBytes,
                PixelFormat = Native.PixelFormatRgba8
            };
            var opts = Native.BshDiagnoseOptions.Create(0);
            var diag = Native.BshDiagnosis.Create();
            var st = Native.sony2fuji_diagnose_image(ref buf, ref opts, ref diag);
            if (st != Native.StatusOk)
                throw new InvalidOperationException($"sony2fuji_diagnose_image failed with status {st}.");

            var effectiveWindow = skinWindow ?? AgentSkinTargetWindow.Default;
            var sampledAnchors = new List<AgentAnchorSampleMetrics>();
            AgentSkinAnchorMetrics? explicitSkin = null;

            if (anchors is { Count: > 0 })
            {
                foreach (var anchor in anchors)
                {
                    var nx = (float)Math.Clamp(anchor.NormX, 0.0, 1.0);
                    var ny = (float)Math.Clamp(anchor.NormY, 0.0, 1.0);
                    var query = Native.BshSampleQuery.Create(nx, ny, (float)Math.Clamp(anchor.RadiusNorm, 0.0, 0.25));
                    var sample = Native.BshSampleResult.Create();
                    var sSt = Native.sony2fuji_sample_region_bsh(ref buf, ref query, ref sample);
                    if (sSt == Native.StatusOk)
                    {
                        var luma = 0.2126 * sample.SrgbRgb[0] + 0.7152 * sample.SrgbRgb[1] + 0.0722 * sample.SrgbRgb[2];
                        var item = new AgentAnchorSampleMetrics(
                            anchor.Id,
                            nx,
                            ny,
                            luma,
                            sample.Hsb[0],
                            sample.Hsb[1],
                            sample.Hsb[2],
                            [(int)sample.Rgb8Bit[0], (int)sample.Rgb8Bit[1], (int)sample.Rgb8Bit[2]],
                            FormatHslChannel(sample.NearestHslChannel));
                        sampledAnchors.Add(item);
                        if (string.Equals(anchor.Kind, "skin", StringComparison.OrdinalIgnoreCase) && explicitSkin == null)
                        {
                            explicitSkin = new AgentSkinAnchorMetrics(
                                Detected: true,
                                SaturationPct: sample.Hsb[1],
                                LightnessPct: sample.Hsb[2],
                                InTargetWindow: effectiveWindow.Contains(sample.Hsb[1], sample.Hsb[2]),
                                Label: anchor.Id,
                                HueDeg: sample.Hsb[0],
                                Luma: luma);
                        }
                    }
                }
            }

            if (explicitSkin == null)
            {
                var orange = diag.GetHslChannel((int)Native.BshHslChannel.Orange);
                if (orange.Active != 0)
                {
                    explicitSkin = new AgentSkinAnchorMetrics(
                        Detected: true,
                        SaturationPct: orange.MeanSatPct,
                        LightnessPct: orange.MeanBrightnessPct,
                        InTargetWindow: effectiveWindow.Contains(orange.MeanSatPct, orange.MeanBrightnessPct),
                        Label: "orange_hsl",
                        HueDeg: orange.MeanHueDeg,
                        Luma: orange.MeanBrightnessPct / 100.0);
                }
                else
                {
                    explicitSkin = new AgentSkinAnchorMetrics(false, 0, 0, true, "none", null, 0);
                }
            }

            var histInts = histogram != null && histogram.Length > 0
                ? histogram.Select(v => (int)Math.Min(int.MaxValue, v)).ToList()
                : BuildSyntheticTonalBins(diag);

            return new AgentScopesMetrics(
                Width: width,
                Height: height,
                MeanLuma01: diag.MeanLuma01,
                LumaP05: diag.LumaP05,
                LumaP50: diag.LumaP50,
                LumaP95: diag.LumaP95,
                DynamicSpread: diag.DynamicSpreadP95MinusP05,
                ShadowCrushPct: diag.ShadowCrushPct,
                HighlightClipPct: diag.WhiteBlowoutPct,
                ChannelClipHighAnyPct: diag.ChannelClipHighAnyPct,
                OversatPct: diag.MeltingSaturationPct,
                MeanSatPct: diag.MeanSPct,
                P95SatPct: diag.P95SPct,
                ROverG: diag.ROverG,
                BOverG: diag.BOverG,
                CastHint: FormatCastHint(diag.CastHint),
                Histogram: histInts,
                SkinAnchor: explicitSkin,
                Anchors: sampledAnchors,
                BlacksPct: diag.Blacks0_10Pct,
                ShadowsPct: diag.Shadows10_35Pct,
                MidtonesPct: diag.Midtones35_65Pct,
                LightsPct: diag.Lights65_90Pct,
                HighlightsPct: diag.Highlights90_100Pct);
        }
        finally
        {
            handle.Free();
        }
    }

    private static List<int> BuildSyntheticTonalBins(Native.BshDiagnosis diag) =>
    [
        (int)Math.Round(diag.Blacks0_10Pct * 10),
        (int)Math.Round(diag.Shadows10_35Pct * 10),
        (int)Math.Round(diag.Midtones35_65Pct * 10),
        (int)Math.Round(diag.Lights65_90Pct * 10),
        (int)Math.Round(diag.Highlights90_100Pct * 10)
    ];

    private static string FormatCastHint(Native.BshCastHint hint) => hint switch
    {
        Native.BshCastHint.Balanced => "balanced",
        Native.BshCastHint.WarmYellowAmber => "warm_yellow_amber",
        Native.BshCastHint.CoolBlue => "cool_blue",
        Native.BshCastHint.Green => "green",
        Native.BshCastHint.Magenta => "magenta",
        _ => "insufficient_neutrals"
    };

    private static string FormatHslChannel(Native.BshHslChannel ch) => ch switch
    {
        Native.BshHslChannel.Red => "red",
        Native.BshHslChannel.Orange => "orange",
        Native.BshHslChannel.Yellow => "yellow",
        Native.BshHslChannel.Green => "green",
        Native.BshHslChannel.Aqua => "aqua",
        Native.BshHslChannel.Blue => "blue",
        Native.BshHslChannel.Purple => "purple",
        Native.BshHslChannel.Magenta => "magenta",
        _ => "orange"
    };
}
