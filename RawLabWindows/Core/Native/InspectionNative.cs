using System.Buffers;
using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal readonly record struct PointColorSwatchPreview(
    byte SrcR,
    byte SrcG,
    byte SrcB,
    byte ShiftedR,
    byte ShiftedG,
    byte ShiftedB);

internal static class InspectionNative
{
    internal static Native.InspectionOverlayMode ToNative(InspectionOverlayMode mode) => mode switch
    {
        InspectionOverlayMode.SketchLuminance => Native.InspectionOverlayMode.SketchLuminance,
        InspectionOverlayMode.WarmCoolBW => Native.InspectionOverlayMode.WarmCoolBw,
        InspectionOverlayMode.OversaturationHeatmap => Native.InspectionOverlayMode.OversaturationHeatmap,
        InspectionOverlayMode.SkinHueAmplification => Native.InspectionOverlayMode.SkinHueAmplification,
        InspectionOverlayMode.NeutralGray50 => Native.InspectionOverlayMode.NeutralGray50,
        _ => Native.InspectionOverlayMode.None,
    };

    internal static Native.InspectionSample CreateNativeSample() => new()
    {
        Version = Native.InspectionSampleVersion,
        StructSize = (uint)Marshal.SizeOf<Native.InspectionSample>(),
    };

    internal static InspectionColorSample FromNative(in Native.InspectionSample s) =>
        new(s.R, s.G, s.B, s.HueDeg, s.SaturationPct, s.BrightnessPct, s.Luminance);

    internal static InspectionColorSample ColorFromRgb(byte r, byte g, byte b)
    {
        var sample = CreateNativeSample();
        if (Native.sony2fuji_inspection_color_from_rgb(r, g, b, ref sample) != Native.StatusOk)
            return new InspectionColorSample(r, g, b, 0.0, 0.0, 0.0, 0.0);
        return FromNative(sample);
    }

    internal static bool HasValidBgraBounds(int bufferLength, int width, int height, int stride) =>
        width > 0 && height > 0 && stride > 0 &&
        (long)stride >= (long)width * 4 &&
        bufferLength >= (long)(height - 1) * stride + (long)width * 4;

    private static InspectionColorSample? SampleBgra32Pinned(
        byte[] pixels,
        int validLength,
        int width,
        int height,
        int stride,
        double normX,
        double normY,
        int radiusPx)
    {
        var handle = GCHandle.Alloc(pixels, GCHandleType.Pinned);
        try
        {
            var buf = new Native.Buffer
            {
                Data = handle.AddrOfPinnedObject(),
                Size = (nuint)validLength,
                Width = (uint)width,
                Height = (uint)height,
                Stride = (uint)stride,
                PixelFormat = Native.PixelFormatBgra8,
            };
            var sample = CreateNativeSample();
            var status = Native.sony2fuji_inspection_sample_patch(
                ref buf, normX, normY, (uint)Math.Max(0, radiusPx), ref sample);
            return status == Native.StatusOk ? FromNative(sample) : null;
        }
        finally
        {
            handle.Free();
        }
    }

    internal static InspectionColorSample? SampleBgra32(
        byte[] pixels,
        int width,
        int height,
        int stride,
        double normX,
        double normY,
        int radiusPx)
    {
        if (pixels == null || !HasValidBgraBounds(pixels.Length, width, height, stride) ||
            !double.IsFinite(normX) || !double.IsFinite(normY))
            return null;
        return SampleBgra32Pinned(pixels, pixels.Length, width, height, stride, normX, normY, radiusPx);
    }

    internal static InspectionColorSample? SampleBgra32(
        ReadOnlySpan<byte> pixels,
        int width,
        int height,
        int stride,
        double normX,
        double normY,
        int radiusPx)
    {
        if (!HasValidBgraBounds(pixels.Length, width, height, stride) ||
            !double.IsFinite(normX) || !double.IsFinite(normY))
            return null;

        var rented = ArrayPool<byte>.Shared.Rent(pixels.Length);
        try
        {
            pixels.CopyTo(rented);
            return SampleBgra32Pinned(rented, pixels.Length, width, height, stride, normX, normY, radiusPx);
        }
        finally
        {
            ArrayPool<byte>.Shared.Return(rented);
        }
    }

    internal static (byte R, byte G, byte B) ApplyOverlayPixel(byte r, byte g, byte b, InspectionOverlayMode mode)
    {
        if (Native.sony2fuji_inspection_overlay_pixel(r, g, b, ToNative(mode), out var outR, out var outG, out var outB) != Native.StatusOk)
            return (r, g, b);
        return (outR, outG, outB);
    }

    internal static void ApplyOverlayBgra32(
        byte[] src,
        byte[] dst,
        int width,
        int height,
        int srcStride,
        int dstStride,
        InspectionOverlayMode mode)
    {
        if (src is not null && ReferenceEquals(src, dst))
            throw new ArgumentException("Source and destination buffers must not alias.", nameof(dst));
        if (src == null || dst == null ||
            !HasValidBgraBounds(src.Length, width, height, srcStride) ||
            !HasValidBgraBounds(dst.Length, width, height, dstStride))
            return;

        var srcHandle = GCHandle.Alloc(src, GCHandleType.Pinned);
        var dstHandle = GCHandle.Alloc(dst, GCHandleType.Pinned);
        try
        {
            var srcBuf = new Native.Buffer
            {
                Data = srcHandle.AddrOfPinnedObject(),
                Size = (nuint)src.Length,
                Width = (uint)width,
                Height = (uint)height,
                Stride = (uint)srcStride,
                PixelFormat = Native.PixelFormatBgra8,
            };
            var dstBuf = new Native.Buffer
            {
                Data = dstHandle.AddrOfPinnedObject(),
                Size = (nuint)dst.Length,
                Width = (uint)width,
                Height = (uint)height,
                Stride = (uint)dstStride,
                PixelFormat = Native.PixelFormatBgra8,
            };
            Native.CheckWithoutSession(
                Native.sony2fuji_inspection_render_overlay(ref srcBuf, ToNative(mode), ref dstBuf));
        }
        finally
        {
            dstHandle.Free();
            srcHandle.Free();
        }
    }

    internal static (int Width, int Height) InferSourceSize(int outputWidth, int outputHeight, GeometrySettings options)
    {
        var safeW = Math.Max(1, outputWidth);
        var safeH = Math.Max(1, outputHeight);
        try
        {
            var geom = options.NativeConfig();
            var persp = options.NativePerspectiveConfig();
            if (Native.sony2fuji_geometry_infer_source_size(
                    (uint)safeW, (uint)safeH, ref geom, ref persp, out var srcW, out var srcH) == Native.StatusOk &&
                srcW > 0 && srcH > 0)
            {
                return ((int)srcW, (int)srcH);
            }
        }
        catch (ArgumentOutOfRangeException)
        {
        }
        return (safeW, safeH);
    }

    internal static (double X, double Y)? OutputNormToSourceNorm(
        double outX,
        double outY,
        int sourceWidth,
        int sourceHeight,
        GeometrySettings geometry)
    {
        if (!double.IsFinite(outX) || !double.IsFinite(outY) || sourceWidth < 1 || sourceHeight < 1)
            return null;
        try
        {
            var geom = geometry.NativeConfig();
            var persp = geometry.NativePerspectiveConfig();
            if (Native.sony2fuji_geometry_output_norm_to_source_norm(
                    (uint)sourceWidth, (uint)sourceHeight, ref geom, ref persp,
                    outX, outY, out var srcX, out var srcY, out var valid) == Native.StatusOk &&
                valid != 0)
            {
                return (srcX, srcY);
            }
        }
        catch (ArgumentOutOfRangeException)
        {
        }
        return null;
    }

    internal static (double X, double Y)? SourceNormToOutputNorm(
        double srcX,
        double srcY,
        int sourceWidth,
        int sourceHeight,
        GeometrySettings geometry)
    {
        if (!double.IsFinite(srcX) || !double.IsFinite(srcY) || sourceWidth < 1 || sourceHeight < 1)
            return null;
        try
        {
            var geom = geometry.NativeConfig();
            var persp = geometry.NativePerspectiveConfig();
            if (Native.sony2fuji_geometry_source_norm_to_output_norm(
                    (uint)sourceWidth, (uint)sourceHeight, ref geom, ref persp,
                    srcX, srcY, out var outX, out var outY, out var valid) == Native.StatusOk &&
                valid != 0)
            {
                return (outX, outY);
            }
        }
        catch (ArgumentOutOfRangeException)
        {
        }
        return null;
    }

    internal static PointColorSwatchPreview? PointColorPreviewSwatch(PointColorSwatch swatch)
    {
        var srcRgb = new float[3];
        var shiftedRgb = new float[3];
        if (Native.sony2fuji_point_color_preview_swatch(
                (float)swatch.SrcHue,
                (float)swatch.SrcSaturation,
                (float)swatch.SrcLuminance,
                (float)swatch.HueShift,
                (float)swatch.SaturationShift,
                (float)swatch.LuminanceShift,
                srcRgb,
                shiftedRgb) != Native.StatusOk)
        {
            return null;
        }
        static byte ToByte(float value) =>
            (byte)Math.Clamp(Math.Round((float.IsFinite(value) ? value : 0f) * 255.0), 0, 255);
        return new PointColorSwatchPreview(
            ToByte(srcRgb[0]), ToByte(srcRgb[1]), ToByte(srcRgb[2]),
            ToByte(shiftedRgb[0]), ToByte(shiftedRgb[1]), ToByte(shiftedRgb[2]));
    }

    internal static PointColorSwatch SwatchFromSample(InspectionColorSample sample)
    {
        var hue = double.IsFinite(sample.HueDeg) ? Math.Clamp(sample.HueDeg, 0.0, 359.999) : 0.0;
        var sat = double.IsFinite(sample.SaturationPct) ? Math.Clamp(sample.SaturationPct / 100.0, 0.0, 1.0) : 0.0;
        var lum = double.IsFinite(sample.BrightnessPct) ? Math.Clamp(sample.BrightnessPct / 100.0, 0.0, 1.0) : 0.0;
        return new PointColorSwatch(SrcHue: hue, SrcSaturation: sat, SrcLuminance: lum);
    }

    internal static FocusPointInfo InspectRawFocusPoint(string? inputPath)
    {
        if (string.IsNullOrEmpty(inputPath))
            return new FocusPointInfo(Available: false, Status: FocusPointStatus.Unavailable);

        var native = new Native.FocusPointInfo
        {
            Version = Native.FocusPointInfoVersion,
            StructSize = (uint)Marshal.SizeOf<Native.FocusPointInfo>(),
            Reserved0 = 0,
        };
        var status = Native.sony2fuji_inspect_raw_focus_point(inputPath, ref native);
        if (status != Native.StatusOk)
            return new FocusPointInfo(Available: false, Status: FocusPointStatus.Unavailable);

        return FromNative(native);
    }

    internal static FocusPointProjection? ProjectFocusPoint(FocusPointInfo info, GeometrySettings geometry) =>
        ProjectFocusPoint(IntPtr.Zero, null, info, geometry, useSession: false);

    internal static FocusPointProjection? ProjectFocusPoint(
        IntPtr sessionHandle,
        string? inputPath,
        FocusPointInfo info,
        GeometrySettings geometry,
        bool useSession = true)
    {
        try
        {
            var nativeInfo = ToNative(info);
            var geom = geometry.NativeConfig();
            var persp = geometry.NativePerspectiveConfig();
            var proj = new Native.FocusPointProjection
            {
                Version = Native.FocusPointProjectionVersion,
                StructSize = (uint)Marshal.SizeOf<Native.FocusPointProjection>(),
                Reserved0 = 0,
                Reserved1 = 0,
            };
            var status = useSession
                ? Native.sony2fuji_session_project_focus_point(sessionHandle, inputPath, ref nativeInfo, ref geom, ref persp, ref proj)
                : Native.sony2fuji_project_focus_point(ref nativeInfo, ref geom, ref persp, ref proj);
            return status == Native.StatusOk ? FromNative(proj) : null;
        }
        catch (ArgumentOutOfRangeException)
        {
            return null;
        }
    }

    private static FocusPointStatus FromNative(Native.FocusPointStatus status) => status switch
    {
        Native.FocusPointStatus.Available => FocusPointStatus.Available,
        Native.FocusPointStatus.ManualFocus => FocusPointStatus.ManualFocus,
        Native.FocusPointStatus.NoAfMetadata => FocusPointStatus.NoAfMetadata,
        Native.FocusPointStatus.UnsupportedFormat => FocusPointStatus.UnsupportedFormat,
        Native.FocusPointStatus.OutsideCrop => FocusPointStatus.OutsideCrop,
        Native.FocusPointStatus.NotRaw => FocusPointStatus.NotRaw,
        _ => FocusPointStatus.Unavailable,
    };

    private static Native.FocusPointStatus ToNative(FocusPointStatus status) => status switch
    {
        FocusPointStatus.Available => Native.FocusPointStatus.Available,
        FocusPointStatus.ManualFocus => Native.FocusPointStatus.ManualFocus,
        FocusPointStatus.NoAfMetadata => Native.FocusPointStatus.NoAfMetadata,
        FocusPointStatus.UnsupportedFormat => Native.FocusPointStatus.UnsupportedFormat,
        FocusPointStatus.OutsideCrop => Native.FocusPointStatus.OutsideCrop,
        FocusPointStatus.NotRaw => Native.FocusPointStatus.NotRaw,
        _ => Native.FocusPointStatus.Unavailable,
    };

    private static FocusPointSource FromNative(Native.FocusPointSource source) => source switch
    {
        Native.FocusPointSource.SonyFocusLocation => FocusPointSource.SonyFocusLocation,
        Native.FocusPointSource.SonyFlexibleSpot => FocusPointSource.SonyFlexibleSpot,
        Native.FocusPointSource.CanonAfInfo => FocusPointSource.CanonAfInfo,
        Native.FocusPointSource.NikonAfInfo => FocusPointSource.NikonAfInfo,
        Native.FocusPointSource.FujiFocusPixel => FocusPointSource.FujiFocusPixel,
        Native.FocusPointSource.OlympusAf => FocusPointSource.OlympusAf,
        Native.FocusPointSource.PentaxRicohAf => FocusPointSource.PentaxRicohAf,
        Native.FocusPointSource.PanasonicAf => FocusPointSource.PanasonicAf,
        Native.FocusPointSource.ExifSubjectArea => FocusPointSource.ExifSubjectArea,
        _ => FocusPointSource.None,
    };

    private static Native.FocusPointSource ToNative(FocusPointSource source) => source switch
    {
        FocusPointSource.SonyFocusLocation => Native.FocusPointSource.SonyFocusLocation,
        FocusPointSource.SonyFlexibleSpot => Native.FocusPointSource.SonyFlexibleSpot,
        FocusPointSource.CanonAfInfo => Native.FocusPointSource.CanonAfInfo,
        FocusPointSource.NikonAfInfo => Native.FocusPointSource.NikonAfInfo,
        FocusPointSource.FujiFocusPixel => Native.FocusPointSource.FujiFocusPixel,
        FocusPointSource.OlympusAf => Native.FocusPointSource.OlympusAf,
        FocusPointSource.PentaxRicohAf => Native.FocusPointSource.PentaxRicohAf,
        FocusPointSource.PanasonicAf => Native.FocusPointSource.PanasonicAf,
        FocusPointSource.ExifSubjectArea => Native.FocusPointSource.ExifSubjectArea,
        _ => Native.FocusPointSource.None,
    };

    private static FocusModeKind FromNative(Native.FocusModeKind mode) => mode switch
    {
        Native.FocusModeKind.Auto => FocusModeKind.Auto,
        Native.FocusModeKind.Manual => FocusModeKind.Manual,
        _ => FocusModeKind.Unknown,
    };

    private static Native.FocusModeKind ToNative(FocusModeKind mode) => mode switch
    {
        FocusModeKind.Auto => Native.FocusModeKind.Auto,
        FocusModeKind.Manual => Native.FocusModeKind.Manual,
        _ => Native.FocusModeKind.Unknown,
    };

    private static FocusPointInfo FromNative(in Native.FocusPointInfo native) => new(
        Available: native.Available != 0,
        Status: FromNative(native.Status),
        Source: FromNative(native.Source),
        FocusMode: FromNative(native.FocusMode),
        OrientedSourceWidth: (int)native.OrientedSourceWidth,
        OrientedSourceHeight: (int)native.OrientedSourceHeight,
        NormX: native.NormX,
        NormY: native.NormY,
        NormWidth: native.NormWidth,
        NormHeight: native.NormHeight,
        HasBox: native.HasBox != 0,
        ExifOrientation: native.ExifOrientation,
        RawFlip: native.RawFlip);

    private static Native.FocusPointInfo ToNative(in FocusPointInfo info) => new()
    {
        Version = Native.FocusPointInfoVersion,
        StructSize = (uint)Marshal.SizeOf<Native.FocusPointInfo>(),
        Available = info.Available ? 1 : 0,
        Status = ToNative(info.Status),
        Source = ToNative(info.Source),
        FocusMode = ToNative(info.FocusMode),
        OrientedSourceWidth = (uint)Math.Max(0, info.OrientedSourceWidth),
        OrientedSourceHeight = (uint)Math.Max(0, info.OrientedSourceHeight),
        NormX = info.NormX,
        NormY = info.NormY,
        NormWidth = info.NormWidth,
        NormHeight = info.NormHeight,
        HasBox = info.HasBox ? 1 : 0,
        ExifOrientation = info.ExifOrientation,
        RawFlip = info.RawFlip,
        Reserved0 = 0,
    };

    private static FocusPointProjection FromNative(in Native.FocusPointProjection native) => new(
        Visible: native.Visible != 0,
        HasBox: native.HasBox != 0,
        NormX: native.NormX,
        NormY: native.NormY,
        NormWidth: native.NormWidth,
        NormHeight: native.NormHeight,
        OutputWidth: (int)native.OutputWidth,
        OutputHeight: (int)native.OutputHeight);
}
