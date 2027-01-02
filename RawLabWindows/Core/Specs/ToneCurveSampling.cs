namespace RawLab.Windows;

internal static class ToneCurveSampling
{
    internal static IReadOnlyList<ToneCurvePoint> Samples(ToneCurveSettings curve,
        ToneCurveChannel channel = ToneCurveChannel.Rgb, bool? includeParametric = null, int count = 257)
    {
        if (count is < 2 or > 4097) throw new ArgumentOutOfRangeException(nameof(count));
        var useParametric = includeParametric ?? (channel == ToneCurveChannel.Rgb);
        var shape = curve.Shape(channel);
        var evalShape = shape.Mode == ToneCurveMode.Custom ? shape : ToneCurveShape.Identity;
        var config = evalShape.NativeConfig();
        var x = Enumerable.Range(0, count).Select(i => (double)i / (count - 1)).ToArray();
        var y = new double[count];
        if (useParametric) {
            var param = curve.Parametric.NativeConfig();
            Native.CheckWithoutSession(Native.sony2fuji_sample_tone_curve_v2(ref config, ref param, x, y, (uint)count));
        } else {
            Native.CheckWithoutSession(Native.SampleToneCurveV2WithoutParametric(ref config, IntPtr.Zero, x, y, (uint)count));
        }
        return x.Zip(y, (input, output) => new ToneCurvePoint(input, output)).ToArray();
    }

    internal static double SampleParametricValue(ToneCurveSettings curve, double x)
    {
        if (!double.IsFinite(x)) return x;
        var config = ToneCurveShape.Identity.NativeConfig();
        var param = curve.Parametric.NativeConfig();
        double[] xs = [x], ys = [x];
        Native.CheckWithoutSession(Native.sony2fuji_sample_tone_curve_v2(ref config, ref param, xs, ys, 1));
        return ys[0];
    }

    /// <summary>采样画布实际要画的曲线（含未换算的旧 S 曲线；参数曲线视图叠加点曲线与参数曲线）。</summary>
    internal static IReadOnlyList<ToneCurvePoint> SampledDisplayPoints(
        ToneCurveSettings curve,
        ToneCurveChannel channel = ToneCurveChannel.Rgb,
        bool includeParametric = false,
        double legacyPercent = 0,
        bool isHdr = false,
        int count = 257)
    {
        if (count is < 2 or > 4097) throw new ArgumentOutOfRangeException(nameof(count));
        var targetShape = curve.Shape(channel);
        var hasLegacyS = channel == ToneCurveChannel.Rgb &&
                         targetShape.Mode == ToneCurveMode.Legacy &&
                         Math.Abs(legacyPercent) > 1e-6;
        if (!hasLegacyS)
            return Samples(curve, channel, includeParametric, count);
        if (isHdr)
        {
            var hdrShape = ToneCurveShape.FromLegacySCurve(legacyPercent, isHdr: true);
            return Samples(curve.Replacing(ToneCurveChannel.Rgb, hdrShape), ToneCurveChannel.Rgb, includeParametric, count);
        }
        if (includeParametric && !curve.Parametric.IsIdentity)
        {
            var paramSamples = Samples(curve, ToneCurveChannel.Rgb, includeParametric: true, count);
            var combined = new ToneCurvePoint[paramSamples.Count];
            for (var i = 0; i < paramSamples.Count; i++)
                combined[i] = new(paramSamples[i].X, ToneCurveShape.EvaluateSdrLegacySCurve(paramSamples[i].Y, legacyPercent));
            return combined;
        }
        var legacySamples = new ToneCurvePoint[count];
        for (var i = 0; i < count; i++)
        {
            var px = (double)i / (count - 1);
            legacySamples[i] = new(px, ToneCurveShape.EvaluateSdrLegacySCurve(px, legacyPercent));
        }
        return legacySamples;
    }

    /// <summary>求单条点曲线在 x 处的纵坐标（不含参数曲线，用于点击曲线空白处精准落点不跳变）。</summary>
    internal static double SampledPointCurveValue(
        ToneCurveSettings curve,
        double x,
        ToneCurveChannel channel = ToneCurveChannel.Rgb,
        double legacyPercent = 0,
        bool isHdr = false)
    {
        var clamped = Math.Clamp(x, 0.0, 1.0);
        if (!double.IsFinite(x)) return clamped;
        var targetShape = curve.Shape(channel);
        if (targetShape.Mode == ToneCurveMode.Legacy)
        {
            if (channel != ToneCurveChannel.Rgb || Math.Abs(legacyPercent) <= 1e-6)
                return clamped;
            if (isHdr)
            {
                var hdrShape = ToneCurveShape.FromLegacySCurve(legacyPercent, isHdr: true);
                return SampledPointCurveValue(curve.Replacing(ToneCurveChannel.Rgb, hdrShape), clamped, ToneCurveChannel.Rgb);
            }
            return ToneCurveShape.EvaluateSdrLegacySCurve(clamped, legacyPercent);
        }
        var config = targetShape.NativeConfig();
        double[] xs = [clamped], ys = [clamped];
        Native.CheckWithoutSession(Native.SampleToneCurveV2WithoutParametric(ref config, IntPtr.Zero, xs, ys, 1));
        return ys[0];
    }
}
