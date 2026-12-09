namespace RawLab.Windows;

public static class LocalMaskCanvasMath
{
    public static (int SourceWidth, int SourceHeight) InferSourceSize(int outputWidth, int outputHeight, GeometrySettings geometry)
    {
        var w = Math.Max(1, outputWidth);
        var h = Math.Max(1, outputHeight);
        if (geometry.IsIdentity) return (w, h);
        try
        {
            if (Native.IsNativeLibraryAvailable())
                return InspectionNative.InferSourceSize(w, h, geometry);
        }
        catch (DllNotFoundException) { }
        catch (EntryPointNotFoundException) { }
        return (w, h);
    }

    public static (double OutX, double OutY) SourceNormToOutputNorm(
        double srcX, double srcY, int outputWidth, int outputHeight, GeometrySettings geometry)
    {
        if (geometry.IsIdentity) return (srcX, srcY);
        var (srcW, srcH) = InferSourceSize(outputWidth, outputHeight, geometry);
        try
        {
            if (Native.IsNativeLibraryAvailable())
            {
                return MapWithJacobianExtrapolation(
                    srcX,
                    srcY,
                    (px, py) => InspectionNative.SourceNormToOutputNorm(px, py, srcW, srcH, geometry),
                    anchorMin: 0.01,
                    anchorMax: 0.99) ?? (srcX, srcY);
            }
        }
        catch (DllNotFoundException) { }
        catch (EntryPointNotFoundException) { }
        return (srcX, srcY);
    }

    public static (double SrcX, double SrcY) OutputNormToSourceNorm(
        double outX, double outY, int outputWidth, int outputHeight, GeometrySettings geometry)
    {
        if (geometry.IsIdentity) return (outX, outY);
        var (srcW, srcH) = InferSourceSize(outputWidth, outputHeight, geometry);
        try
        {
            if (Native.IsNativeLibraryAvailable())
            {
                return MapWithJacobianExtrapolation(
                    outX,
                    outY,
                    (px, py) => InspectionNative.OutputNormToSourceNorm(px, py, srcW, srcH, geometry),
                    anchorMin: 0.02,
                    anchorMax: 0.98) ?? (outX, outY);
            }
        }
        catch (DllNotFoundException) { }
        catch (EntryPointNotFoundException) { }
        return (outX, outY);
    }

    internal static (double X, double Y)? MapWithJacobianExtrapolation(
        double x,
        double y,
        Func<double, double, (double X, double Y)?> mapper,
        double anchorMin = 0.01,
        double anchorMax = 0.99)
    {
        if (!double.IsFinite(x) || !double.IsFinite(y)) return null;
        if (mapper(x, y) is { } direct) return direct;

        const double eps = 0.01;
        var ax = Math.Clamp(x, anchorMin, anchorMax);
        var ay = Math.Clamp(y, anchorMin, anchorMax);

        if (TryExtrapolateAt(x, y, ax, ay, eps, mapper) is { } extrapolated)
            return extrapolated;
        if ((Math.Abs(ax - 0.5) > 1e-9 || Math.Abs(ay - 0.5) > 1e-9) &&
            TryExtrapolateAt(x, y, 0.5, 0.5, eps, mapper) is { } centerExtrapolated)
            return centerExtrapolated;
        return null;
    }

    private static (double X, double Y)? TryExtrapolateAt(
        double x,
        double y,
        double ax,
        double ay,
        double eps,
        Func<double, double, (double X, double Y)?> mapper)
    {
        if (mapper(ax, ay) is not { } o0 ||
            mapper(ax + eps, ay) is not { } ox ||
            mapper(ax, ay + eps) is not { } oy)
        {
            return null;
        }

        var dx = x - ax;
        var dy = y - ay;
        return (
            o0.X + ((ox.X - o0.X) / eps) * dx + ((oy.X - o0.X) / eps) * dy,
            o0.Y + ((ox.Y - o0.Y) / eps) * dx + ((oy.Y - o0.Y) / eps) * dy);
    }

    public static double ProjectSourceNormRadiusToCanvas(
        double srcX,
        double srcY,
        double srcRadiusNorm,
        int outputWidth,
        int outputHeight,
        GeometrySettings geometry,
        double canvasWidth,
        double canvasHeight)
    {
        var (srcW, srcH) = InferSourceSize(outputWidth, outputHeight, geometry);
        var srcMax = Math.Max(srcW, srcH);
        var dx = srcRadiusNorm * srcMax / srcW;
        var dy = srcRadiusNorm * srcMax / srcH;

        var (ox0, oy0) = SourceNormToOutputNorm(srcX, srcY, outputWidth, outputHeight, geometry);
        var (ox1, oy1) = SourceNormToOutputNorm(srcX + dx, srcY, outputWidth, outputHeight, geometry);
        var (ox2, oy2) = SourceNormToOutputNorm(srcX, srcY + dy, outputWidth, outputHeight, geometry);

        var rx = double.Hypot((ox1 - ox0) * canvasWidth, (oy1 - oy0) * canvasHeight);
        var ry = double.Hypot((ox2 - ox0) * canvasWidth, (oy2 - oy0) * canvasHeight);
        return Math.Max(3.0, (rx + ry) * 0.5);
    }

    public static IReadOnlyList<(double OutX, double OutY)> ProjectRadialEllipsePoints(
        LocalMaskRadialParams radial,
        int outputWidth,
        int outputHeight,
        GeometrySettings geometry,
        int segments = 48)
    {
        var rad = radial.RotationDeg * (Math.PI / 180.0);
        var cos = Math.Cos(rad);
        var sin = Math.Sin(rad);
        var result = new List<(double OutX, double OutY)>(segments);
        for (var i = 0; i < segments; i++)
        {
            var theta = (2.0 * Math.PI * i) / segments;
            var lx = Math.Cos(theta) * radial.RadiusX;
            var ly = Math.Sin(theta) * radial.RadiusY;
            var sx = radial.Center.X + lx * cos - ly * sin;
            var sy = radial.Center.Y + lx * sin + ly * cos;
            result.Add(SourceNormToOutputNorm(sx, sy, outputWidth, outputHeight, geometry));
        }
        return result;
    }

    public static IReadOnlyList<LocalMaskPoint> DecimateMaskStrokePoints(
        IReadOnlyList<LocalMaskPoint> points,
        int maxPoints = LocalMaskLimits.MaxBrushPointsPerStroke)
    {
        if (points.Count <= maxPoints) return points;
        if (maxPoints <= 2) return [points[0], points[^1]];
        var result = new List<LocalMaskPoint>(maxPoints) { points[0] };
        var step = (points.Count - 1.0) / (maxPoints - 1.0);
        for (var i = 1; i < maxPoints - 1; i++)
        {
            var idx = (int)Math.Round(i * step);
            idx = Math.Clamp(idx, 1, points.Count - 2);
            result.Add(points[idx]);
        }
        result.Add(points[^1]);
        return result;
    }

    public static IReadOnlyList<SpotHealPoint> DecimateSpotStrokePoints(
        IReadOnlyList<SpotHealPoint> points,
        int maxPoints = SpotHealLimits.MaxStrokePointsPerItem)
    {
        if (points.Count <= maxPoints) return points;
        if (maxPoints <= 2) return [points[0], points[^1]];
        var result = new List<SpotHealPoint>(maxPoints) { points[0] };
        var step = (points.Count - 1.0) / (maxPoints - 1.0);
        for (var i = 1; i < maxPoints - 1; i++)
        {
            var idx = (int)Math.Round(i * step);
            idx = Math.Clamp(idx, 1, points.Count - 2);
            result.Add(points[idx]);
        }
        result.Add(points[^1]);
        return result;
    }

    public static double StepRadius(double current, bool increase, double min, double max)
    {
        var factor = increase ? 1.18 : 1.0 / 1.18;
        var delta = increase ? Math.Max(0.002, current * (factor - 1.0)) : -Math.Max(0.002, current * (1.0 - factor));
        return Math.Clamp(Math.Round(current + delta, 4, MidpointRounding.AwayFromZero), min, max);
    }

    public static double StepFeather(double current, bool increase) =>
        Math.Clamp(Math.Round(current + (increase ? 5.0 : -5.0), 1, MidpointRounding.AwayFromZero), 0.0, 100.0);
}
