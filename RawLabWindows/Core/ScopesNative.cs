using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal static class ScopesNative
{
    internal static ScopesSnapshot ComputeScopes(
        byte[] pixels,
        int width,
        int height,
        int strideBytes,
        int pixelFormat,
        ScopesComputeOptions options)
    {
        ArgumentNullException.ThrowIfNull(pixels);
        ArgumentNullException.ThrowIfNull(options);
        if (width <= 0 || height <= 0 || strideBytes < width * 4)
        {
            throw new ArgumentException("Invalid image buffer dimensions for scopes.");
        }
        var requiredBytes = checked((long)strideBytes * height);
        if (pixels.LongLength < requiredBytes)
        {
            throw new ArgumentException("Pixel buffer smaller than stride * height.", nameof(pixels));
        }

        uint flags = 0;
        if (options.IncludeLumaWaveform)
        {
            flags |= (uint)Native.ScopesFlag.LumaWaveform;
            if (options.IncludeWaveformStats)
            {
                flags |= (uint)Native.ScopesFlag.WaveformStats;
            }
        }
        if (options.IncludeRgbParade)
        {
            flags |= (uint)Native.ScopesFlag.RgbParade;
        }
        if (options.IncludeVectorscope)
        {
            flags |= (uint)Native.ScopesFlag.Vectorscope;
        }

        var wfCols = checked((int)options.WaveformCols);
        var wfRows = checked((int)options.WaveformRows);
        var paradeCols = checked((int)options.ParadeCols);
        var paradeRows = checked((int)options.ParadeRows);
        var vsSize = checked((int)options.VectorscopeSize);

        var wfCount = options.IncludeLumaWaveform ? checked(wfCols * wfRows) : 0;
        var statsCount = (options.IncludeLumaWaveform && options.IncludeWaveformStats) ? wfCols : 0;
        var paradeCount = options.IncludeRgbParade ? checked(paradeCols * paradeRows) : 0;
        var vsCount = options.IncludeVectorscope ? checked(vsSize * vsSize) : 0;

        var wfOut = wfCount > 0 ? new float[wfCount] : Array.Empty<float>();
        var statsOut = statsCount > 0 ? new Native.ScopeWaveformColStatsV1[statsCount] : Array.Empty<Native.ScopeWaveformColStatsV1>();
        var paradeROut = paradeCount > 0 ? new float[paradeCount] : Array.Empty<float>();
        var paradeGOut = paradeCount > 0 ? new float[paradeCount] : Array.Empty<float>();
        var paradeBOut = paradeCount > 0 ? new float[paradeCount] : Array.Empty<float>();
        var vsOut = vsCount > 0 ? new float[vsCount] : Array.Empty<float>();

        var config = Native.ScopesConfigV1.Create();
        config.Flags = flags;
        config.SampleStride = options.SampleStride;
        config.WaveformCols = options.WaveformCols;
        config.WaveformRows = options.WaveformRows;
        config.ParadeCols = options.ParadeCols;
        config.ParadeRows = options.ParadeRows;
        config.VectorscopeSize = options.VectorscopeSize;
        config.ToneCurveSampleMode = options.ToneCurveSampleMode;

        var anchors = options.Anchors;
        var anchorCount = Math.Min(anchors.Count, (int)Native.ScopesMaxPinnedAnchors);
        config.AnchorCount = (uint)anchorCount;
        if (anchorCount > 0) config.Anchor0 = ToNativeQuery(anchors[0]);
        if (anchorCount > 1) config.Anchor1 = ToNativeQuery(anchors[1]);
        if (anchorCount > 2) config.Anchor2 = ToNativeQuery(anchors[2]);
        if (anchorCount > 3) config.Anchor3 = ToNativeQuery(anchors[3]);
        if (options.LiveProbe is { Active: true } live)
        {
            config.LiveProbe = ToNativeQuery(live);
        }

        var result = Native.ScopesResultV1.Create();

        var handles = new List<GCHandle>(8);
        IntPtr toneCurvePtr = IntPtr.Zero;
        try
        {
            var pixelHandle = GCHandle.Alloc(pixels, GCHandleType.Pinned);
            handles.Add(pixelHandle);

            var imageBuffer = new Native.Buffer
            {
                Data = pixelHandle.AddrOfPinnedObject(),
                Size = (nuint)pixels.LongLength,
                Width = (uint)width,
                Height = (uint)height,
                Stride = (uint)strideBytes,
                PixelFormat = pixelFormat,
            };

            if (wfOut.Length > 0)
            {
                var h = GCHandle.Alloc(wfOut, GCHandleType.Pinned);
                handles.Add(h);
                result.LumaWaveform = h.AddrOfPinnedObject();
                result.LumaWaveformCapacity = (uint)wfOut.Length;
            }
            if (statsOut.Length > 0)
            {
                var h = GCHandle.Alloc(statsOut, GCHandleType.Pinned);
                handles.Add(h);
                result.WaveformColStats = h.AddrOfPinnedObject();
                result.WaveformColStatsCapacity = (uint)statsOut.Length;
            }
            if (paradeROut.Length > 0)
            {
                var hr = GCHandle.Alloc(paradeROut, GCHandleType.Pinned);
                var hg = GCHandle.Alloc(paradeGOut, GCHandleType.Pinned);
                var hb = GCHandle.Alloc(paradeBOut, GCHandleType.Pinned);
                handles.Add(hr);
                handles.Add(hg);
                handles.Add(hb);
                result.ParadeR = hr.AddrOfPinnedObject();
                result.ParadeG = hg.AddrOfPinnedObject();
                result.ParadeB = hb.AddrOfPinnedObject();
                result.ParadeCapacity = (uint)paradeROut.Length;
            }
            if (vsOut.Length > 0)
            {
                var h = GCHandle.Alloc(vsOut, GCHandleType.Pinned);
                handles.Add(h);
                result.Vectorscope = h.AddrOfPinnedObject();
                result.VectorscopeCapacity = (uint)vsOut.Length;
            }

            if (options.ToneCurve is { } curve)
            {
                toneCurvePtr = AllocNativeToneCurve(curve);
                config.ToneCurve = toneCurvePtr;
            }

            var status = Native.sony2fuji_compute_scopes(ref imageBuffer, ref config, ref result);
            if (status != 0)
            {
                throw new InvalidOperationException($"sony2fuji_compute_scopes failed (status {status})");
            }
        }
        finally
        {
            FreeNativeToneCurve(toneCurvePtr);
            for (var i = handles.Count - 1; i >= 0; i--)
            {
                if (handles[i].IsAllocated)
                {
                    handles[i].Free();
                }
            }
        }

        var mappedStats = statsOut.Length > 0
            ? new ScopeWaveformColumnStats[statsOut.Length]
            : Array.Empty<ScopeWaveformColumnStats>();
        for (var i = 0; i < statsOut.Length; i++)
        {
            var s = statsOut[i];
            mappedStats[i] = new ScopeWaveformColumnStats(s.MinLuma, s.P10Luma, s.P50Luma, s.P90Luma, s.MaxLuma, s.MeanLuma);
        }

        var targets = new[]
        {
            MapTarget(ScopesSnapshot.TargetLabels[0], result.VectorscopeTarget0),
            MapTarget(ScopesSnapshot.TargetLabels[1], result.VectorscopeTarget1),
            MapTarget(ScopesSnapshot.TargetLabels[2], result.VectorscopeTarget2),
            MapTarget(ScopesSnapshot.TargetLabels[3], result.VectorscopeTarget3),
            MapTarget(ScopesSnapshot.TargetLabels[4], result.VectorscopeTarget4),
            MapTarget(ScopesSnapshot.TargetLabels[5], result.VectorscopeTarget5),
        };

        var mappedAnchors = new List<ScopeProbeLocus?>(anchorCount);
        ReadOnlySpan<Native.ScopeProbeResultV1> rawAnchors =
        [
            result.Anchor0,
            result.Anchor1,
            result.Anchor2,
            result.Anchor3,
        ];
        for (var i = 0; i < anchorCount; i++)
        {
            mappedAnchors.Add(
                anchors[i].Active && rawAnchors[i].Valid != 0
                    ? MapProbe($"anchor-{i}", anchors[i].NormX, anchors[i].NormY, rawAnchors[i])
                    : null);
        }

        ScopeProbeLocus? mappedLive = null;
        if (options.LiveProbe is { Active: true } liveQuery && result.LiveProbe.Valid != 0)
        {
            mappedLive = MapProbe("live", liveQuery.NormX, liveQuery.NormY, result.LiveProbe);
        }

        return new ScopesSnapshot
        {
            SampledWidth = result.SampledWidth,
            SampledHeight = result.SampledHeight,
            EffectiveStride = result.EffectiveStride,
            SampledPixels = result.SampledPixels,
            WaveformCols = options.IncludeLumaWaveform ? wfCols : 0,
            WaveformRows = options.IncludeLumaWaveform ? wfRows : 0,
            LumaWaveform = wfOut,
            WaveformColStats = mappedStats,
            ParadeCols = options.IncludeRgbParade ? paradeCols : 0,
            ParadeRows = options.IncludeRgbParade ? paradeRows : 0,
            ParadeR = paradeROut,
            ParadeG = paradeGOut,
            ParadeB = paradeBOut,
            VectorscopeSize = options.IncludeVectorscope ? vsSize : 0,
            Vectorscope = vsOut,
            VectorscopeTargets = targets,
            SkinLine = (new ScopePointF(result.SkinLineX0, result.SkinLineY0), new ScopePointF(result.SkinLineX1, result.SkinLineY1)),
            Anchors = mappedAnchors,
            LiveProbe = mappedLive,
        };
    }

    internal static ScopeProbeLocus? ProjectRgb(
        float r,
        float g,
        float b,
        float normX,
        ToneCurveSettings? toneCurve,
        Native.ScopeToneCurveSampleMode sampleMode,
        string id = "projected")
    {
        var probeResult = Native.ScopeProbeResultV1.Create();
        IntPtr toneCurvePtr = IntPtr.Zero;
        try
        {
            if (toneCurve != null)
            {
                toneCurvePtr = AllocNativeToneCurve(toneCurve);
            }
            var status = Native.sony2fuji_scopes_project_rgb(r, g, b, normX, toneCurvePtr, sampleMode, ref probeResult);
            if (status != 0)
            {
                throw new InvalidOperationException($"sony2fuji_scopes_project_rgb failed (status {status})");
            }
        }
        finally
        {
            FreeNativeToneCurve(toneCurvePtr);
        }
        return probeResult.Valid != 0 ? MapProbe(id, normX, 0.5, probeResult) : null;
    }

    internal static byte[] RenderTrace(
        Native.ScopeTraceKind kind,
        Native.ScopeTracePixelFormat pixelFormat,
        int width,
        int height,
        float[] plane0,
        float[]? plane1 = null,
        float[]? plane2 = null)
    {
        ArgumentNullException.ThrowIfNull(plane0);
        if (width <= 0 || width > 512 || height <= 0 || height > 512)
        {
            throw new ArgumentOutOfRangeException(nameof(width), "Scope trace dimensions must be in [1, 512].");
        }

        var planeCount = checked(width * height);
        if (plane0.Length < planeCount)
        {
            throw new ArgumentException("Primary scope trace plane is smaller than width * height.", nameof(plane0));
        }

        int outputWidth;
        switch (kind)
        {
            case Native.ScopeTraceKind.LumaWaveform:
                if (plane1 != null || plane2 != null)
                {
                    throw new ArgumentException("Luma waveform trace does not accept secondary planes.");
                }
                outputWidth = width;
                break;

            case Native.ScopeTraceKind.RgbParade:
                ArgumentNullException.ThrowIfNull(plane1);
                ArgumentNullException.ThrowIfNull(plane2);
                if (plane1.Length < planeCount || plane2.Length < planeCount)
                {
                    throw new ArgumentException("RGB parade trace planes must be at least width * height.");
                }
                outputWidth = checked(width * 3);
                break;

            case Native.ScopeTraceKind.Vectorscope:
                if (width != height)
                {
                    throw new ArgumentException("Vectorscope trace dimensions must be square.", nameof(height));
                }
                if (plane1 != null || plane2 != null)
                {
                    throw new ArgumentException("Vectorscope trace does not accept secondary planes.");
                }
                outputWidth = width;
                break;

            default:
                throw new ArgumentOutOfRangeException(nameof(kind), kind, "Unsupported scope trace kind.");
        }

        var outBytes = new byte[checked(outputWidth * height * 4)];
        var handles = new List<GCHandle>(4);
        try
        {
            var h0 = GCHandle.Alloc(plane0, GCHandleType.Pinned);
            handles.Add(h0);
            var p1 = IntPtr.Zero;
            var p2 = IntPtr.Zero;
            if (plane1 != null)
            {
                var h1 = GCHandle.Alloc(plane1, GCHandleType.Pinned);
                handles.Add(h1);
                p1 = h1.AddrOfPinnedObject();
            }
            if (plane2 != null)
            {
                var h2 = GCHandle.Alloc(plane2, GCHandleType.Pinned);
                handles.Add(h2);
                p2 = h2.AddrOfPinnedObject();
            }
            var hOut = GCHandle.Alloc(outBytes, GCHandleType.Pinned);
            handles.Add(hOut);

            var status = Native.sony2fuji_scopes_render_trace(
                kind,
                pixelFormat,
                (uint)width,
                (uint)height,
                h0.AddrOfPinnedObject(),
                p1,
                p2,
                hOut.AddrOfPinnedObject(),
                (nuint)outBytes.Length);
            if (status != 0)
            {
                throw new InvalidOperationException($"sony2fuji_scopes_render_trace failed (status {status})");
            }
            return outBytes;
        }
        finally
        {
            for (var i = handles.Count - 1; i >= 0; i--)
            {
                if (handles[i].IsAllocated)
                {
                    handles[i].Free();
                }
            }
        }
    }

    private static Native.ScopeProbeQueryV1 ToNativeQuery(ScopeProbeQuery query) => new()
    {
        NormX = (float)Math.Clamp(query.NormX, 0.0, 1.0),
        NormY = (float)Math.Clamp(query.NormY, 0.0, 1.0),
        RadiusPx = query.RadiusPx,
        Active = query.Active ? 1u : 0u,
    };

    private static ScopeVectorscopeTarget MapTarget(string label, Native.ScopeVectorscopeTargetV1 raw) =>
        new(label, raw.X75, raw.Y75, raw.X100, raw.Y100);

    private static ScopeProbeLocus? MapProbe(string id, double normX, double normY, Native.ScopeProbeResultV1 raw)
    {
        if (raw.Valid == 0)
        {
            return null;
        }
        var rgb = raw.Rgb ?? [0f, 0f, 0f];
        var paradeY = raw.ParadeY ?? [0f, 0f, 0f];
        var tcX = raw.ToneCurveX ?? [0f, 0f, 0f, 0f];
        var tcY = raw.ToneCurveY ?? [0f, 0f, 0f, 0f];
        return new ScopeProbeLocus
        {
            Id = id,
            NormX = normX,
            NormY = normY,
            R = rgb[0],
            G = rgb[1],
            B = rgb[2],
            Luma = raw.Luma,
            Cb = raw.Cb,
            Cr = raw.Cr,
            WaveformX = raw.WaveformX,
            WaveformY = raw.WaveformY,
            ParadeX = raw.ParadeX,
            ParadeR = paradeY[0],
            ParadeG = paradeY[1],
            ParadeB = paradeY[2],
            VectorscopeX = raw.VectorscopeX,
            VectorscopeY = raw.VectorscopeY,
            ToneCurvePoints =
            [
                new ScopePointF(tcX[0], tcY[0]),
                new ScopePointF(tcX[1], tcY[1]),
                new ScopePointF(tcX[2], tcY[2]),
                new ScopePointF(tcX[3], tcY[3]),
            ],
        };
    }

    private static IntPtr AllocNativeToneCurve(ToneCurveSettings curve)
    {
        var nativeConfig = curve.NativeSetV2Config();
        var ptr = Marshal.AllocHGlobal(Marshal.SizeOf<Native.ToneCurveSetV2Config>());
        Marshal.StructureToPtr(nativeConfig, ptr, fDeleteOld: false);
        return ptr;
    }

    private static void FreeNativeToneCurve(IntPtr ptr)
    {
        if (ptr == IntPtr.Zero)
        {
            return;
        }
        Marshal.DestroyStructure<Native.ToneCurveSetV2Config>(ptr);
        Marshal.FreeHGlobal(ptr);
    }
}
